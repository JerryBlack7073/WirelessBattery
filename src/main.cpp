// Wireless Battery - tray app showing the battery level of wireless mice, headsets and Bluetooth devices.
#include <windows.h>
#include <shellapi.h>
#include <dbt.h>
#include <initguid.h>
#include <hidclass.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "devices.h"
#include "i18n.h"
#include "labels.h"
#include "memory_cleanup.h"
#include "report.h"
#include "system_usage.h"
#include "widget.h"

namespace {

constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT WM_RESULTS = WM_APP + 2;
constexpr UINT WM_WIDGET_CLICK = WM_APP + 3;
constexpr UINT WM_USAGE = WM_APP + 4;
constexpr UINT WM_CLEANUP_COMPLETE = WM_APP + 5;
constexpr UINT_PTR TIMER_DEBOUNCE = 1;
constexpr UINT_PTR TIMER_WIDGET = 2;
constexpr DWORD POLL_INTERVAL_MS = 60 * 1000;
constexpr DWORD USAGE_INTERVAL_MS = 1000;
constexpr int LOW_BATTERY = 15;
constexpr UINT USAGE_TRAY_ID = 1;

enum MenuId : UINT {
    ID_REFRESH = 100, ID_AUTOSTART, ID_HIDE_LAST_KNOWN, ID_WIDGET_BACKGROUND, ID_EXIT, ID_MODE_WIDGET, ID_MODE_TRAY, ID_SUPPORT, ID_REPORT,
    ID_BRAND_COLORS, ID_STACKED, ID_CLEAN_MEMORY,
    ID_CLEAN_OPT_WORKING_SET = 200, ID_CLEAN_OPT_SYSTEM_FILE_CACHE, ID_CLEAN_OPT_STANDBY_PRIO0,
    ID_CLEAN_OPT_MODIFIED_FILE_CACHE, ID_CLEAN_OPT_REGISTRY_CACHE, ID_CLEAN_OPT_COMBINE_LISTS,
    ID_CLEAN_OPT_MODIFIED_LIST, ID_CLEAN_OPT_STANDBY_LIST, ID_CLEAN_OPT_RESET,
    ID_LANG_AUTO = 400, ID_LANG_ADD, ID_LANG_FIRST,  // "Language": ID_LANG_FIRST + 0..63
    ID_MONITOR_ALL = 300, ID_MONITOR_MAIN, ID_MONITOR_FIRST,  // "Show the widget on": ID_MONITOR_FIRST + 0..31
    ID_DEVICE_FIRST = 1000
};
enum DeviceCmd : UINT { DEV_TOGGLE, DEV_LEFT, DEV_RIGHT, DEV_TOGGLE_TEMP, DEV_STRIDE = 4 };

const wchar_t* kMeterCpuKey = L"meter:cpu";
const wchar_t* kMeterGpuKey = L"meter:gpu";
const wchar_t* kMeterMemoryKey = L"meter:memory";

const wchar_t* kAppName = L"Wireless Battery";
const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t* kRunValue = L"WirelessBattery";

const wchar_t* kSettingsKey = L"Software\\WirelessBattery";

HINSTANCE g_inst;
HWND g_hwnd;
HANDLE g_refreshEvt, g_stopEvt, g_worker, g_usageWorker;
UINT g_taskbarCreatedMsg;
bool g_lightTaskbar;
bool g_wantWidget = true;      // user's choice: taskbar widget (default) or tray icons
bool g_useWidget = false;      // what is actually shown right now
bool g_hideLastKnown = false;  // hide (last known) / asleep devices from taskbar and tray
std::wstring g_widgetMonitor = L"all";  // which taskbars show the widget: "all", "main" or one monitor id
bool g_widgetBackground = false;  // draw a plate behind the taskbar text (transparent taskbar themes)
bool g_stacked = false;      // icon above the percentage (menu option)
bool g_brandColors = false;  // off by default; known brands get their color (Razer green, Logitech blue, ...)
bool g_showCpuUsage = true;  // show CPU utilization on taskbar (on by default)
bool g_showGpuUsage = true;  // show GPU utilization on taskbar (on by default)
bool g_showMemoryUsage = true;  // show physical memory utilization on taskbar (on by default)
bool g_showCpuTemp = false;  // show CPU thermal zone temperature (off by default)
bool g_showGpuTemp = false;  // show GPU temperature (off by default)
DWORD g_cleanupMask = memory_cleanup::kDefaultMask;  // memory cleanup items (7 & 8 off by default)

struct TrayEntry {
    UINT uid = 0;
    DeviceStatus st;
    int lastPct = -1;        // last known percentage, kept while the device sleeps
    ULONGLONG lastSeen = 0;
    bool added = false;
    bool lowWarned = false;
    std::wstring iconSig;    // what the current icon shows, to avoid needless redraws
    HICON icon = nullptr;
};
std::map<std::wstring, TrayEntry> g_entries;
bool g_usageTrayAdded = false;
HICON g_usageTrayIcon = nullptr;
SystemUsage g_usage;  // main window thread only

SRWLOCK g_dataLock = SRWLOCK_INIT;
std::vector<DeviceStatus> g_pendingResults;
bool g_hasPendingResults = false;
SystemUsage g_pendingUsage;
bool g_hasPendingUsage = false;

// ---- helpers ----------------------------------------------------------------------------------

UINT StableId(const std::wstring& key) {
    UINT h = 2166136261u;
    for (wchar_t c : key) { h ^= c; h *= 16777619u; }
    return (h & 0x7FFFFFFF) | 0x100;
}

bool ReadLightTaskbar() {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
        return v != 0;
    return false;
}

void ApplyMenuTheme(bool light) {
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static auto setMode = ux ? (SetPreferredAppModeFn)GetProcAddress(ux, MAKEINTRESOURCEA(135)) : nullptr;
    static auto flush = ux ? (FlushMenuThemesFn)GetProcAddress(ux, MAKEINTRESOURCEA(136)) : nullptr;
    if (setMode) setMode(light ? 3 : 2);
    if (flush) flush();
}

std::wstring ExePath() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}

// Devices the user chose to hide (by key), stored as a REG_MULTI_SZ.
std::set<std::wstring> g_hidden;

void LoadHidden() {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"HiddenDevices", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || !size)
        return;
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1, 0);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"HiddenDevices", RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &size) != ERROR_SUCCESS)
        return;
    for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) g_hidden.insert(p);
}

void SaveHidden() {
    std::wstring multi;
    for (const auto& k : g_hidden) { multi += k; multi.push_back(L'\0'); }
    multi.push_back(L'\0');
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"HiddenDevices", REG_MULTI_SZ, multi.data(), (DWORD)(multi.size() * sizeof(wchar_t)));
}

bool IsHidden(const std::wstring& key) { return g_hidden.count(key) != 0; }

// The user's left-to-right order (device keys), stored as a REG_MULTI_SZ. Devices not in it follow
// in the default order (by type, then name).
std::vector<std::wstring> g_order;

void LoadOrder() {
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"DeviceOrder", RRF_RT_REG_MULTI_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || !size)
        return;
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1, 0);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"DeviceOrder", RRF_RT_REG_MULTI_SZ, nullptr, buf.data(), &size) != ERROR_SUCCESS)
        return;
    for (const wchar_t* p = buf.data(); *p; p += wcslen(p) + 1) g_order.push_back(p);
}

void SaveOrder() {
    if (g_order.size() > 64) {
        // Evict stale historical keys first so current visible items, meters and known hidden devices are never dropped.
        auto isKnownOrActive = [](const std::wstring& k) {
            return k == kMeterCpuKey || k == kMeterGpuKey || k == kMeterMemoryKey ||
                   g_entries.count(k) != 0 || g_hidden.count(k) != 0;
        };
        for (auto it = g_order.begin(); it != g_order.end() && g_order.size() > 64;) {
            if (!isKnownOrActive(*it)) it = g_order.erase(it);
            else ++it;
        }
        if (g_order.size() > 64) g_order.resize(64);
    }
    std::wstring multi;
    for (const auto& k : g_order) { multi += k; multi.push_back(L'\0'); }
    multi.push_back(L'\0');
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"DeviceOrder", REG_MULTI_SZ, multi.data(), (DWORD)(multi.size() * sizeof(wchar_t)));
}

bool IsEntryHidden(const TrayEntry& e) {
    return IsHidden(e.st.key) || (g_hideLastKnown && (e.st.asleep || (e.st.percent < 0 && e.lastPct >= 0)));
}

bool LoadBoolSetting(const wchar_t* name, bool defaultVal) {
    DWORD v = defaultVal ? 1 : 0, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, name, RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v != 0;
}

void SaveBoolSetting(const wchar_t* name, bool on) {
    DWORD v = on ? 1 : 0;
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, name, REG_DWORD, &v, sizeof(v));
}

bool LoadWidgetMode() { return LoadBoolSetting(L"TaskbarWidget", true); }
void SaveWidgetMode(bool on) { SaveBoolSetting(L"TaskbarWidget", on); }
bool LoadHideLastKnown() { return LoadBoolSetting(L"HideLastKnownDevices", false); }
void SaveHideLastKnown(bool on) { SaveBoolSetting(L"HideLastKnownDevices", on); }
bool LoadWidgetBackground() { return LoadBoolSetting(L"WidgetBackground", false); }
void SaveWidgetBackground(bool on) { SaveBoolSetting(L"WidgetBackground", on); }
std::wstring LoadWidgetMonitor() {
    wchar_t buf[512] = {};
    DWORD size = sizeof(buf) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetMonitor", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS && buf[0])
        return buf;
    return LoadBoolSetting(L"OtherTaskbars", true) ? L"all" : L"main";  // the earlier on/off toggle
}
void SaveWidgetMonitor(const std::wstring& v) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetMonitor", REG_SZ, v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
}
void SetWidgetMonitor(const std::wstring& v) {
    g_widgetMonitor = v;
    SaveWidgetMonitor(v);
    widget::SetMonitorChoice(v);
}
bool LoadStacked() { return LoadBoolSetting(L"StackedLayout", false); }
void SaveStacked(bool on) { SaveBoolSetting(L"StackedLayout", on); }
bool LoadBrandColors() { return LoadBoolSetting(L"BrandColors", false); }
void SaveBrandColors(bool on) { SaveBoolSetting(L"BrandColors", on); }
bool LoadShowCpuUsage() { return LoadBoolSetting(L"ShowCpuUsage", true); }
void SaveShowCpuUsage(bool on) { SaveBoolSetting(L"ShowCpuUsage", on); }
bool LoadShowGpuUsage() { return LoadBoolSetting(L"ShowGpuUsage", true); }
void SaveShowGpuUsage(bool on) { SaveBoolSetting(L"ShowGpuUsage", on); }
bool LoadShowCpuTemp() { return LoadBoolSetting(L"ShowCpuTemperature", false); }
void SaveShowCpuTemp(bool on) { SaveBoolSetting(L"ShowCpuTemperature", on); }
bool LoadShowGpuTemp() { return LoadBoolSetting(L"ShowGpuTemperature", false); }
void SaveShowGpuTemp(bool on) { SaveBoolSetting(L"ShowGpuTemperature", on); }
bool LoadShowMemoryUsage() { return LoadBoolSetting(L"ShowMemoryUsage", true); }
void SaveShowMemoryUsage(bool on) { SaveBoolSetting(L"ShowMemoryUsage", on); }
bool IsCpuMeterShown() { return g_showCpuUsage || g_showCpuTemp; }
bool IsGpuMeterShown() { return g_showGpuUsage || g_showGpuTemp; }
bool IsMemoryMeterShown() { return g_showMemoryUsage; }
DWORD LoadCleanupMask() {
    DWORD v = memory_cleanup::kDefaultMask, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"MemoryCleanupMask", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
        return v & memory_cleanup::kAllMask;
    return memory_cleanup::kDefaultMask;
}
void SaveCleanupMask(DWORD mask) {
    DWORD v = mask & memory_cleanup::kAllMask;
    RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"MemoryCleanupMask", REG_DWORD, &v, sizeof(v));
}
void ToggleCleanupFlag(DWORD flag) {
    g_cleanupMask = (g_cleanupMask ^ flag) & memory_cleanup::kAllMask;
    SaveCleanupMask(g_cleanupMask);
}
void ResetCleanupMask() {
    g_cleanupMask = memory_cleanup::kDefaultMask;
    SaveCleanupMask(g_cleanupMask);
}

bool AutostartEnabled() {
    wchar_t buf[MAX_PATH * 2];
    DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS) return false;
    return _wcsicmp(buf, (L"\"" + ExePath() + L"\"").c_str()) == 0;
}

void SetAutostart(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring v = L"\"" + ExePath() + L"\"";
        RegSetValueExW(k, kRunValue, 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, kRunValue);
    }
    RegCloseKey(k);
}

// ---- icon rendering ---------------------------------------------------------------------------
// Draws the percentage as large digits with a small level bar underneath. GDI text is rendered
// white-on-black into a scratch bitmap and its brightness is used as the alpha channel, which
// gives smooth edges on the transparent icon.

struct Rgb { BYTE r, g, b; };

HICON RenderIcon(const std::wstring& text, int barPct, Rgb textColor, Rgb barColor, bool dim) {
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
    UINT dpi = taskbar ? GetDpiForWindow(taskbar) : 0;
    const int S = GetSystemMetricsForDpi(SM_CXSMICON, dpi ? dpi : GetDpiForSystem());
    const int barH = std::max(2, S / 8);
    const int textH = S - barH - 1;

    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    // scratch bitmap for the glyphs
    const int W = S * 3, H = S * 2;
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    void* sbits = nullptr;
    HBITMAP scratch = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &sbits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(dc, scratch);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    auto* sp = static_cast<DWORD*>(sbits);

    int bx0 = 0, by0 = 0, bx1 = -1, by1 = -1;
    for (int fh = textH * 2; fh >= 6; fh--) {
        HFONT f = CreateFontW(-fh, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HGDIOBJ oldF = SelectObject(dc, f);
        SetTextCharacterExtra(dc, text.size() >= 3 ? -1 : 0);
        memset(sbits, 0, (size_t)W * H * 4);
        TextOutW(dc, 2, 0, text.c_str(), (int)text.size());
        GdiFlush();
        SelectObject(dc, oldF);
        DeleteObject(f);
        bx0 = W; by0 = H; bx1 = -1; by1 = -1;
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
                if (sp[y * W + x] & 0xFF) { bx0 = std::min(bx0, x); bx1 = std::max(bx1, x); by0 = std::min(by0, y); by1 = std::max(by1, y); }
        if (bx1 < 0) break;
        if (bx1 - bx0 + 1 <= S && by1 - by0 + 1 <= textH) break;
    }

    // final icon bitmap
    bi.bmiHeader.biWidth = S;
    bi.bmiHeader.biHeight = -S;
    void* ibits = nullptr;
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &ibits, nullptr, 0);
    auto* ip = static_cast<DWORD*>(ibits);
    memset(ip, 0, (size_t)S * S * 4);
    const int alphaScale = dim ? 140 : 255;
    auto put = [&](int x, int y, Rgb c, int a) {
        if (x < 0 || y < 0 || x >= S || y >= S || a <= 0) return;
        a = a * alphaScale / 255;
        ip[y * S + x] = ((DWORD)a << 24) | ((DWORD)c.r << 16) | ((DWORD)c.g << 8) | c.b;  // straight alpha
    };
    if (bx1 >= 0) {
        int gw = bx1 - bx0 + 1, gh = by1 - by0 + 1;
        int ox = (S - gw) / 2, oy = (textH - gh) / 2;
        for (int y = 0; y < gh; y++)
            for (int x = 0; x < gw; x++)
                put(ox + x, oy + y, textColor, sp[(by0 + y) * W + (bx0 + x)] & 0xFF);
    }
    // level bar: faint track + filled part
    int fill = barPct < 0 ? 0 : std::max(barPct > 0 ? 1 : 0, (barPct * S + 50) / 100);
    for (int y = S - barH; y < S; y++)
        for (int x = 0; x < S; x++) {
            if (x < fill) put(x, y, barColor, 255);
            else put(x, y, g_lightTaskbar ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 }, 70);
        }

    SelectObject(dc, oldBmp);
    DeleteObject(scratch);
    DeleteDC(dc);

    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
    {
        HDC mdc = CreateCompatibleDC(nullptr);
        HGDIOBJ o = SelectObject(mdc, mask);
        PatBlt(mdc, 0, 0, S, S, BLACKNESS);
        SelectObject(mdc, o);
        DeleteDC(mdc);
    }
    ICONINFO ii{ TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(mask);
    DeleteObject(color);
    return icon;
}

Rgb Foreground() { return g_lightTaskbar ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 }; }

Accent AccentFor(const DeviceStatus& s) { return g_brandColors ? BrandOf(s) : Accent::None; }

HICON IconFor(int pct, bool charging, bool dim, Accent accent) {
    Rgb fg = Foreground();
    BrandColor bc = AccentColor(accent, g_lightTaskbar);
    Rgb bar = charging        ? Rgb{ 0, 170, 255 }
            : pct <= LOW_BATTERY ? Rgb{ 232, 32, 48 }
            : pct <= 30       ? Rgb{ 255, 150, 0 }
            : accent != Accent::None ? Rgb{ bc.r, bc.g, bc.b }
                              : Rgb{ 30, 190, 90 };
    Rgb text = (!charging && pct >= 0 && pct <= LOW_BATTERY) ? Rgb{ 240, 50, 60 } : fg;
    std::wstring t = pct < 0 ? L"?" : std::to_wstring(pct);
    return RenderIcon(t, pct, text, bar, dim);
}

// ---- tray management --------------------------------------------------------------------------

void CopyTip(wchar_t* dst, size_t cap, const std::wstring& s) {
    wcsncpy(dst, s.c_str(), cap - 1);
    dst[cap - 1] = 0;
}

std::wstring StatusText(const TrayEntry& e) {
    const auto& s = e.st;
    if (!s.connected) return T(L"off / not connected");
    std::wstring t;
    if (!s.levelText.empty() && s.percent >= 0) t = T(s.levelText);
    else if (s.percent >= 0) t = std::to_wstring(s.percent) + L"%";
    else if (e.lastPct >= 0) t = TF(L"{percent}% (last known)", { { L"percent", std::to_wstring(e.lastPct) } });
    else t = T(L"unknown");
    if (!s.detail.empty() && s.percent >= 0) t += L" (" + s.detail + L")";
    if (s.charging) t += std::wstring(L", ") + T(L"charging");
    if (s.asleep) t += std::wstring(L", ") + T(L"asleep");
    return t;
}

bool TrayCall(DWORD msg, UINT uid, HICON icon, const std::wstring& tip, const wchar_t* infoTitle = nullptr,
              const std::wstring& info = L"") {
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g_hwnd;
    nid.uID = uid;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = icon;
    CopyTip(nid.szTip, ARRAYSIZE(nid.szTip), tip);
    if (infoTitle) {
        nid.uFlags |= NIF_INFO;
        CopyTip(nid.szInfoTitle, ARRAYSIZE(nid.szInfoTitle), infoTitle);
        CopyTip(nid.szInfo, ARRAYSIZE(nid.szInfo), info);
        nid.dwInfoFlags = NIIF_WARNING;
    }
    bool added = Shell_NotifyIconW(msg, &nid) != FALSE;
    if (added && msg == NIM_ADD) {
        nid.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &nid);
    }
    return added;
}

void TrayDelete(UINT uid) {
    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = g_hwnd;
    nid.uID = uid;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

std::wstring UsagePercent(int value) {
    return value < 0 ? L"--" : std::to_wstring(value) + L"%";
}

std::wstring TemperatureText(int value) {
    return value < 0 ? L"--\u00b0C" : std::to_wstring(value) + L"\u00b0C";
}

std::wstring FormatGiB(int mb) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"%.1f GB", static_cast<double>(mb) / 1024.0);
    return buf;
}

std::wstring UsageTooltip() {
    std::wstring tip;
    if (g_showCpuUsage) tip += L"CPU " + UsagePercent(g_usage.cpu);
    if (g_showCpuTemp) {
        if (!tip.empty()) tip += L"\n";
        tip += std::wstring(T(L"System temperature")) + L" " + TemperatureText(g_usage.systemTemperature);
    }
    if (g_showGpuUsage || g_showGpuTemp) {
        if (!tip.empty()) tip += L"\n";
        tip += L"GPU";
        if (g_showGpuUsage) tip += L" " + UsagePercent(g_usage.gpu);
        if (g_showGpuTemp) tip += (g_showGpuUsage ? L"  " : L" ") + TemperatureText(g_usage.gpuTemperature);
    }
    if (g_showMemoryUsage) {
        if (!tip.empty()) tip += L"\n";
        tip += std::wstring(T(L"Memory")) + L" " + UsagePercent(g_usage.memory);
        if (g_usage.memoryUsedMb >= 0 && g_usage.memoryTotalMb > 0)
            tip += L" (" + FormatGiB(g_usage.memoryUsedMb) + L" / " + FormatGiB(g_usage.memoryTotalMb) + L")";
        if (g_usage.pagefile >= 0)
            tip += L"\n" + std::wstring(T(L"Pagefile")) + L" " + UsagePercent(g_usage.pagefile);
    }
    return tip;
}

void UpdateUsageTray() {
    // Keep the tray icon available as an interactive fallback whenever all taskbar strips are auto-hidden.
    if (g_useWidget && widget::HasVisibleStrip()) {
        if (g_usageTrayAdded) { TrayDelete(USAGE_TRAY_ID); g_usageTrayAdded = false; }
        return;
    }
    if (!g_usageTrayIcon) g_usageTrayIcon = RenderIcon(L"PC", -1, Foreground(), Foreground(), false);
    std::wstring tip = UsageTooltip();
    auto visible = [](const auto& entry) { return entry.second.added; };
    if (std::none_of(g_entries.begin(), g_entries.end(), visible)) {
        if (tip.empty()) tip = L"Wireless Battery";
        tip += std::wstring(L"\n") + T(L"No devices with battery info found");
    } else if (tip.empty()) {
        tip = L"Wireless Battery";
    }
    g_usageTrayAdded = TrayCall(g_usageTrayAdded ? NIM_MODIFY : NIM_ADD, USAGE_TRAY_ID, g_usageTrayIcon, tip);
}

void ApplyEntry(TrayEntry& e) {
    const auto& s = e.st;
    bool visible = s.connected && !g_useWidget && !IsEntryHidden(e);
    if (!visible) {
        if (e.added) { TrayDelete(e.uid); e.added = false; }
        return;
    }
    int shown = s.percent >= 0 ? s.percent : e.lastPct;
    bool dim = s.percent < 0;
    Accent accent = AccentFor(s);
    std::wstring sig = std::to_wstring(shown) + (s.charging ? L"c" : L"") + (dim ? L"d" : L"") + (g_lightTaskbar ? L"l" : L"k") +
                       L"a" + std::to_wstring((int)accent);
    if (sig != e.iconSig || !e.icon) {
        if (e.icon) DestroyIcon(e.icon);
        e.icon = IconFor(shown, s.charging, dim, accent);
        e.iconSig = sig;
    }
    std::wstring tip = s.name + L"\n" + StatusText(e);

    const wchar_t* infoTitle = nullptr;
    std::wstring info;
    if (s.charging || shown > LOW_BATTERY + 10) e.lowWarned = false;
    if (!s.charging && s.percent >= 0 && s.percent <= LOW_BATTERY && !e.lowWarned) {
        e.lowWarned = true;
        infoTitle = T(L"Low battery");
        info = TF(L"{name} is at {percent}%", { { L"name", s.name }, { L"percent", std::to_wstring(s.percent) } });
    }
    TrayCall(e.added ? NIM_MODIFY : NIM_ADD, e.uid, e.icon, tip, infoTitle, info);
    e.added = true;
}

int KindOrder(DeviceKind k) {  // default order: headset first, then mouse, ...
    switch (k) {
        case DeviceKind::Headset:  return 0;
        case DeviceKind::Mouse:    return 1;
        case DeviceKind::Keyboard: return 2;
        case DeviceKind::Gamepad:  return 3;
        case DeviceKind::Phone:    return 4;
        default:                   return 5;
    }
}

bool IsShown(const TrayEntry& e) { return e.st.connected && !IsEntryHidden(e); }

struct OrderSlot {
    std::wstring key;
    TrayEntry* device = nullptr;
    MeterIcon meter = MeterIcon::None;
    bool shown = false;
};

// Devices and system meters in left-to-right order: the user's order first, then wireless devices
// by type and name, followed by CPU and GPU.
std::vector<OrderSlot> OrderedItems(bool shownOnly) {
    std::vector<OrderSlot> list;
    for (auto& [k, e] : g_entries) {
        bool shown = IsShown(e);
        if (!shownOnly || shown) list.push_back({ e.st.key, &e, MeterIcon::None, shown });
    }
    if (!shownOnly || IsCpuMeterShown())
        list.push_back({ kMeterCpuKey, nullptr, MeterIcon::Cpu, IsCpuMeterShown() });
    if (!shownOnly || IsGpuMeterShown())
        list.push_back({ kMeterGpuKey, nullptr, MeterIcon::Gpu, IsGpuMeterShown() });
    if (!shownOnly || IsMemoryMeterShown())
        list.push_back({ kMeterMemoryKey, nullptr, MeterIcon::Memory, IsMemoryMeterShown() });

    auto rank = [](const OrderSlot& s) {
        auto it = std::find(g_order.begin(), g_order.end(), s.key);
        return it == g_order.end() ? INT_MAX : (int)(it - g_order.begin());
    };
    auto defaultGroup = [](const OrderSlot& s) {
        if (s.device) return KindOrder(s.device->st.kind);
        if (s.meter == MeterIcon::Cpu) return 100;
        if (s.meter == MeterIcon::Gpu) return 101;
        return 102;
    };
    std::stable_sort(list.begin(), list.end(), [&](const OrderSlot& a, const OrderSlot& b) {
        int ra = rank(a), rb = rank(b);
        if (ra != rb) return ra < rb;
        int ga = defaultGroup(a), gb = defaultGroup(b);
        if (ga != gb) return ga < gb;
        if (a.device && b.device)
            return a.device->st.name != b.device->st.name ? a.device->st.name < b.device->st.name : a.key < b.key;
        return a.key < b.key;
    });
    return list;
}

void UpdateWidget() {
    if (!g_useWidget) return;
    std::vector<OrderSlot> list = OrderedItems(true);
    // Two devices of one kind share an icon: give each a tiny caption so they can be told apart.
    std::vector<LabelInput> labelIn;
    for (const auto& s : list)
        if (s.device) labelIn.push_back({ s.device->st.kind, s.device->st.name });
    std::vector<std::wstring> labels = ShortLabels(labelIn, 3);
    size_t labelIdx = 0;

    std::vector<WidgetItem> items;
    std::wstring tip;
    auto addMeter = [&](MeterIcon icon, bool showUsage, int usage, bool showTemp, int temperature) {
        if (!showUsage && !showTemp) return;
        WidgetItem item;
        item.meterIcon = icon;
        if (showUsage) {
            item.text = UsagePercent(usage);
            if (showTemp) item.temperature = TemperatureText(temperature);
        } else {
            item.text = TemperatureText(temperature);
        }
        items.push_back(std::move(item));
    };

    for (const auto& s : list) {
        if (s.device) {
            TrayEntry* e = s.device;
            WidgetItem it;
            it.kind = e->st.kind;
            it.percent = e->st.percent >= 0 ? e->st.percent : e->lastPct;
            if (e->st.percent >= 0) it.text = T(e->st.levelText);
            it.charging = e->st.charging;
            it.dim = e->st.percent < 0;
            it.low = !it.charging && it.percent >= 0 && it.percent <= LOW_BATTERY;
            it.bluetooth = e->st.via == L"Bluetooth";
            it.label = labels[labelIdx++];
            it.accent = AccentFor(e->st);
            items.push_back(std::move(it));
            if (!tip.empty()) tip += L"\n";
            tip += e->st.name + L": " + StatusText(*e);
        } else if (s.meter == MeterIcon::Cpu) {
            addMeter(MeterIcon::Cpu, g_showCpuUsage, g_usage.cpu, g_showCpuTemp, g_usage.systemTemperature);
        } else if (s.meter == MeterIcon::Gpu) {
            addMeter(MeterIcon::Gpu, g_showGpuUsage, g_usage.gpu, g_showGpuTemp, g_usage.gpuTemperature);
        } else if (s.meter == MeterIcon::Memory) {
            if (g_showMemoryUsage) {
                WidgetItem item;
                item.meterIcon = MeterIcon::Memory;
                item.text = UsagePercent(g_usage.memory);
                item.low = g_usage.memory >= 90;
                items.push_back(std::move(item));
            }
        }
    }
    if (tip.empty()) tip = std::wstring(L"Wireless Battery: ") + T(L"No devices with battery info found");
    std::wstring usageTip = UsageTooltip();
    if (!usageTip.empty()) tip += L"\n" + usageTip;
    widget::SetItems(items, tip);
    UpdateUsageTray();
}

void OnResults(std::vector<DeviceStatus>& results) {
    std::map<std::wstring, bool> seen;
    for (auto& s : results) {
        auto& e = g_entries[s.key];
        if (!e.uid) e.uid = StableId(s.key);
        std::wstring prevPhysicalId = e.st.physicalId;
        e.st = s;
        if (e.st.physicalId.empty()) e.st.physicalId = prevPhysicalId;
        if (s.percent >= 0) e.lastPct = s.percent;
        e.lastSeen = GetTickCount64();
        seen[s.key] = true;
        ApplyEntry(e);
    }
    for (auto it = g_entries.begin(); it != g_entries.end();) {
        auto& e = it->second;
        // Only migrate and drop an unseen entry when a verified hardware identity (physicalId, e.g. hardware serial)
        // proves that the newly active endpoint is the exact same physical device switching transport modes.
        // Without a verified matching physicalId, always preserve graceSec and existing order keys.
        std::wstring replacementKey;
        if (!seen.count(it->first) && !e.st.physicalId.empty()) {
            for (const DeviceStatus& s : results) {
                if (s.connected && s.key != it->first &&
                    !s.physicalId.empty() && s.physicalId == e.st.physicalId) {
                    replacementKey = s.key;
                    break;
                }
            }
        }
        const bool superseded = !replacementKey.empty();
        if (superseded) {
            auto oldPos = std::find(g_order.begin(), g_order.end(), it->first);
            if (oldPos != g_order.end() && std::find(g_order.begin(), g_order.end(), replacementKey) == g_order.end()) {
                *oldPos = replacementKey;
                SaveOrder();
            }
        }
        // Some receivers drop sleeping devices from the link; keep showing the last value for a while.
        bool inGrace = !seen.count(it->first) && !superseded && e.st.graceSec > 0 && e.st.connected &&
                       GetTickCount64() - e.lastSeen < (ULONGLONG)e.st.graceSec * 1000;
        if (inGrace) {
            e.st.percent = -1;
            e.st.asleep = true;
            ApplyEntry(e);
        }
        if (!seen.count(it->first) && !inGrace) {
            if (it->second.added) TrayDelete(it->second.uid);
            if (it->second.icon) DestroyIcon(it->second.icon);
            it = g_entries.erase(it);
        } else {
            ++it;
        }
    }
    UpdateUsageTray();
    UpdateWidget();
}

// Makes the actual display match the chosen mode; falls back to tray icons if the taskbar
// widget cannot be created (e.g. Explorer not ready yet). Called once a second.
void Reconcile() {
    bool alive = g_wantWidget && widget::Alive();
    if (g_wantWidget && !alive) alive = widget::Create(g_inst, g_hwnd, WM_WIDGET_CLICK, g_lightTaskbar);
    if (!g_wantWidget) widget::Destroy();
    bool changed = alive != g_useWidget;
    g_useWidget = alive;
    if (changed) {
        for (auto& [k, e] : g_entries) ApplyEntry(e);
        UpdateUsageTray();
        UpdateWidget();
    } else if (g_useWidget) {
        widget::Reposition();
        UpdateUsageTray();
    } else if (!g_usageTrayAdded) {
        UpdateUsageTray();
    }
}

void SetMode(bool useWidget) {
    g_wantWidget = useWidget;
    SaveWidgetMode(useWidget);
    Reconcile();
}

void SetWidgetBackground(bool on) {
    g_widgetBackground = on;
    SaveWidgetBackground(on);
    widget::SetBackground(on);
}

void SetHideLastKnown(bool on) {
    g_hideLastKnown = on;
    SaveHideLastKnown(on);
    for (auto& [k, e] : g_entries) ApplyEntry(e);
    UpdateUsageTray();
    UpdateWidget();
}

void ReAddAll() {
    g_usageTrayAdded = false;
    for (auto& [k, e] : g_entries) { e.added = false; ApplyEntry(e); }
    UpdateUsageTray();
}

// Switches the UI language ("" = follow Windows) and redraws everything that shows text.
void SetLanguage(const std::wstring& code);

void RedrawAll() {
    if (g_usageTrayIcon) {
        DestroyIcon(g_usageTrayIcon);
        g_usageTrayIcon = nullptr;
        if (g_usageTrayAdded) { TrayDelete(USAGE_TRAY_ID); g_usageTrayAdded = false; }
    }
    for (auto& [k, e] : g_entries) { e.iconSig.clear(); ApplyEntry(e); }
    UpdateUsageTray();
}

void SetLanguage(const std::wstring& code) {
    i18n::SetChoice(code);
    RedrawAll();  // tray tooltips
    UpdateWidget();
}

void SetStacked(bool on) {
    g_stacked = on;
    SaveStacked(on);
    widget::SetStacked(on);
}

void SetBrandColors(bool on) {
    g_brandColors = on;
    SaveBrandColors(on);
    RedrawAll();
    UpdateWidget();
}

void SetShowCpuUsage(bool on) {
    g_showCpuUsage = on;
    SaveShowCpuUsage(on);
    UpdateUsageTray();
    UpdateWidget();
}

void SetShowGpuUsage(bool on) {
    g_showGpuUsage = on;
    SaveShowGpuUsage(on);
    UpdateUsageTray();
    UpdateWidget();
}

void SetShowCpuTemp(bool on) {
    g_showCpuTemp = on;
    SaveShowCpuTemp(on);
    UpdateUsageTray();
    UpdateWidget();
}

void SetShowGpuTemp(bool on) {
    g_showGpuTemp = on;
    SaveShowGpuTemp(on);
    UpdateUsageTray();
    UpdateWidget();
}

void SetShowMemoryUsage(bool on) {
    g_showMemoryUsage = on;
    SaveShowMemoryUsage(on);
    UpdateUsageTray();
    UpdateWidget();
}

void ToggleHidden(const std::wstring& key) {
    if (!g_hidden.erase(key)) g_hidden.insert(key);
    SaveHidden();
    auto it = g_entries.find(key);
    if (it != g_entries.end()) ApplyEntry(it->second);
    UpdateUsageTray();
    UpdateWidget();
}

// Swaps a shown item (device, CPU, GPU or Memory) with its visible neighbour (dir -1 = left, +1 = right)
// inside the complete saved ordering so hidden and temporarily offline items retain their positions.
void MoveEntry(const std::wstring& key, int dir) {
    std::vector<OrderSlot> shown = OrderedItems(true);
    auto pos = std::find_if(shown.begin(), shown.end(), [&](const OrderSlot& s) { return s.key == key; });
    if (pos == shown.end()) return;
    ptrdiff_t i = pos - shown.begin(), j = i + dir;
    if (j < 0 || j >= (ptrdiff_t)shown.size()) return;

    const std::wstring& keyA = shown[i].key;
    const std::wstring& keyB = shown[j].key;

    std::vector<OrderSlot> all = OrderedItems(false);
    std::vector<std::wstring> order = g_order;
    for (const auto& s : all)
        if (std::find(order.begin(), order.end(), s.key) == order.end())
            order.push_back(s.key);

    auto itA = std::find(order.begin(), order.end(), keyA);
    auto itB = std::find(order.begin(), order.end(), keyB);
    if (itA != order.end() && itB != order.end())
        std::iter_swap(itA, itB);

    g_order = std::move(order);
    SaveOrder();
    UpdateWidget();
}

void CleanMemory() {
    memory_cleanup::Start(g_hwnd, WM_CLEANUP_COMPLETE, g_cleanupMask);
}

void ShowMenu() {
    ApplyMenuTheme(g_lightTaskbar);
    HMENU m = CreatePopupMenu();
    std::vector<std::wstring> keys;  // item index -> key; menu id ID_DEVICE_FIRST + index * DEV_STRIDE + command
    std::vector<OrderSlot> all = OrderedItems(false), shown = OrderedItems(true);
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, T(L"Point at a device to show, hide or move it"));
    for (const OrderSlot& slot : all) {
        const std::wstring& k = slot.key;
        UINT base = ID_DEVICE_FIRST + (UINT)keys.size() * DEV_STRIDE;
        auto pos = std::find_if(shown.begin(), shown.end(), [&](const OrderSlot& s) { return s.key == k; });
        bool canLeft = pos != shown.end() && pos != shown.begin();
        bool canRight = pos != shown.end() && pos + 1 != shown.end();
        HMENU sub = CreatePopupMenu();
        std::wstring line;
        bool checked = false;
        if (slot.device) {
            TrayEntry* e = slot.device;
            checked = !IsHidden(k);
            AppendMenuW(sub, MF_STRING | (checked ? MF_CHECKED : 0), base + DEV_TOGGLE,
                        g_wantWidget ? T(L"Show on the taskbar") : T(L"Show in the tray"));
            line = e->st.name + L":  " + StatusText(*e) + L"   [" + T(e->st.via) + L"]";
        } else if (slot.meter == MeterIcon::Cpu) {
            checked = IsCpuMeterShown();
            AppendMenuW(sub, MF_STRING | (g_showCpuUsage ? MF_CHECKED : 0), base + DEV_TOGGLE, T(L"Show CPU usage"));
            AppendMenuW(sub, MF_STRING | (g_showCpuTemp ? MF_CHECKED : 0), base + DEV_TOGGLE_TEMP, T(L"Show system temperature"));
            line = L"CPU:  " + UsagePercent(g_usage.cpu);
            if (g_showCpuTemp)
                line += L"   " + std::wstring(T(L"System temperature")) + L" " + TemperatureText(g_usage.systemTemperature);
        } else if (slot.meter == MeterIcon::Gpu) {
            checked = IsGpuMeterShown();
            AppendMenuW(sub, MF_STRING | (g_showGpuUsage ? MF_CHECKED : 0), base + DEV_TOGGLE, T(L"Show GPU usage"));
            AppendMenuW(sub, MF_STRING | (g_showGpuTemp ? MF_CHECKED : 0), base + DEV_TOGGLE_TEMP, T(L"Show GPU temperature"));
            line = L"GPU:  " + UsagePercent(g_usage.gpu);
            if (g_showGpuTemp) line += L"   " + TemperatureText(g_usage.gpuTemperature);
        } else {
            checked = IsMemoryMeterShown();
            AppendMenuW(sub, MF_STRING | (g_showMemoryUsage ? MF_CHECKED : 0), base + DEV_TOGGLE, T(L"Show memory usage"));
            line = std::wstring(T(L"Memory")) + L":  " + UsagePercent(g_usage.memory);
        }
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sub, MF_STRING | (canLeft ? 0 : MF_GRAYED), base + DEV_LEFT, g_wantWidget ? T(L"Move left") : T(L"Move up"));
        AppendMenuW(sub, MF_STRING | (canRight ? 0 : MF_GRAYED), base + DEV_RIGHT, g_wantWidget ? T(L"Move right") : T(L"Move down"));
        AppendMenuW(m, MF_POPUP | (checked ? MF_CHECKED : 0), (UINT_PTR)sub, line.c_str());
        keys.push_back(k);
    }
    AppendMenuW(m, MF_STRING | (g_hideLastKnown ? MF_CHECKED : 0), ID_HIDE_LAST_KNOWN, T(L"Hide last known / asleep devices"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g_wantWidget ? MF_CHECKED : 0), ID_MODE_WIDGET, T(L"Show on the taskbar (icon + percentage)"));
    AppendMenuW(m, MF_STRING | (!g_wantWidget ? MF_CHECKED : 0), ID_MODE_TRAY, T(L"Show as tray icons"));
    CheckMenuRadioItem(m, ID_MODE_WIDGET, ID_MODE_TRAY, g_wantWidget ? ID_MODE_WIDGET : ID_MODE_TRAY, MF_BYCOMMAND);
    UINT bgFlags = MF_STRING | (g_widgetBackground ? MF_CHECKED : 0) | (g_wantWidget ? 0 : MF_GRAYED);
    AppendMenuW(m, bgFlags, ID_WIDGET_BACKGROUND, T(L"Background behind taskbar text (for transparent taskbars)"));
    AppendMenuW(m, MF_STRING | (g_stacked ? MF_CHECKED : 0) | (g_wantWidget ? 0 : MF_GRAYED), ID_STACKED, T(L"Icons above percentages (narrower)"));
    // With more than one monitor: choose which taskbars show the widget (all, main only, or one monitor).
    auto monitors = widget::OtherMonitors();
    if (monitors.size() > 31) monitors.resize(31);
    if (!monitors.empty()) {
        HMENU sub = CreatePopupMenu();
        UINT f = MF_STRING | (g_wantWidget ? 0 : MF_GRAYED);
        AppendMenuW(sub, f, ID_MONITOR_ALL, T(L"All monitors"));
        AppendMenuW(sub, f, ID_MONITOR_MAIN, T(L"Main monitor only"));
        UINT checked = g_widgetMonitor == L"main" ? ID_MONITOR_MAIN : ID_MONITOR_ALL;
        bool found = g_widgetMonitor == L"all" || g_widgetMonitor == L"main";
        for (UINT i = 0; i < monitors.size(); i++) {
            AppendMenuW(sub, f, ID_MONITOR_FIRST + i, TF(L"{monitor} only", { { L"monitor", monitors[i].label } }).c_str());
            if (monitors[i].id == g_widgetMonitor) { checked = ID_MONITOR_FIRST + i; found = true; }
        }
        if (!found) {  // the chosen monitor is unplugged: the main taskbar shows the widget meanwhile
            AppendMenuW(sub, MF_STRING | MF_GRAYED, ID_MONITOR_FIRST + 31, T(L"Chosen monitor (not connected, shown on main)"));
            checked = ID_MONITOR_FIRST + 31;
        }
        CheckMenuRadioItem(sub, ID_MONITOR_ALL, ID_MONITOR_FIRST + 31, checked, MF_BYCOMMAND);
        AppendMenuW(m, MF_POPUP | (g_wantWidget ? 0 : MF_GRAYED), (UINT_PTR)sub, T(L"Show the widget on"));
    }
    AppendMenuW(m, MF_STRING | (g_brandColors ? MF_CHECKED : 0), ID_BRAND_COLORS, T(L"Brand colors (Razer green, Logitech blue, ...)"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // Language: automatic, every built-in or user-added language (in its own name), and a way to add one.
    i18n::Init();  // picks up language files added since the last time
    auto languages = i18n::Available();
    if (languages.size() > 64) languages.resize(64);
    {
        HMENU sub = CreatePopupMenu();
        AppendMenuW(sub, MF_STRING, ID_LANG_AUTO, T(L"Automatic (Windows language)"));
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        UINT checked = ID_LANG_AUTO;
        for (UINT i = 0; i < languages.size(); i++) {
            AppendMenuW(sub, MF_STRING, ID_LANG_FIRST + i, languages[i].name.c_str());
            if (!i18n::Choice().empty() && _wcsicmp(languages[i].code.c_str(), i18n::Choice().c_str()) == 0) checked = ID_LANG_FIRST + i;
        }
        CheckMenuRadioItem(sub, ID_LANG_AUTO, ID_LANG_FIRST + 63, checked, MF_BYCOMMAND);
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sub, MF_STRING, ID_LANG_ADD, T(L"Add your own language..."));
        AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, T(L"Language"));
    }
    AppendMenuW(m, MF_STRING, ID_REFRESH, T(L"Refresh now"));
    const bool cleanupAvailable = memory_cleanup::IsFullInstallation();
    const wchar_t* cleanLabel = cleanupAvailable
        ? T(L"Clean memory")
        : T(L"Clean memory (choose full installation to enable)");
    AppendMenuW(m, MF_STRING | ((cleanupAvailable && g_cleanupMask) ? 0 : MF_GRAYED), ID_CLEAN_MEMORY, cleanLabel);
    {
        HMENU sub = CreatePopupMenu();
        auto addOpt = [&](UINT id, DWORD flag, const wchar_t* label) {
            AppendMenuW(sub, MF_STRING | ((g_cleanupMask & flag) ? MF_CHECKED : 0) | (cleanupAvailable ? 0 : MF_GRAYED), id, T(label));
        };
        addOpt(ID_CLEAN_OPT_WORKING_SET, memory_cleanup::kWorkingSet, L"Working set");
        addOpt(ID_CLEAN_OPT_SYSTEM_FILE_CACHE, memory_cleanup::kSystemFileCache, L"System file cache");
        addOpt(ID_CLEAN_OPT_STANDBY_PRIO0, memory_cleanup::kStandbyPriority0, L"Standby list (low priority)");
        addOpt(ID_CLEAN_OPT_MODIFIED_FILE_CACHE, memory_cleanup::kModifiedFileCache, L"Modified file cache");
        addOpt(ID_CLEAN_OPT_REGISTRY_CACHE, memory_cleanup::kRegistryCache, L"Registry cache");
        addOpt(ID_CLEAN_OPT_COMBINE_LISTS, memory_cleanup::kCombineMemoryLists, L"Combine memory lists");
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        addOpt(ID_CLEAN_OPT_MODIFIED_LIST, memory_cleanup::kModifiedList, L"Modified page list (may pause briefly)");
        addOpt(ID_CLEAN_OPT_STANDBY_LIST, memory_cleanup::kStandbyList, L"Standby list (may pause briefly)");
        AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sub, MF_STRING | (cleanupAvailable ? 0 : MF_GRAYED), ID_CLEAN_OPT_RESET, T(L"Reset to defaults"));
        AppendMenuW(m, MF_POPUP | (cleanupAvailable ? 0 : MF_GRAYED), (UINT_PTR)sub, T(L"Memory cleanup options"));
    }
    AppendMenuW(m, MF_STRING | (AutostartEnabled() ? MF_CHECKED : 0), ID_AUTOSTART, T(L"Start with Windows"));
    AppendMenuW(m, MF_STRING, ID_REPORT, T(L"Request support for a device..."));
    AppendMenuW(m, MF_STRING, ID_SUPPORT, T(L"Support the project..."));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, T(L"Exit"));
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | (i18n::Rtl() ? TPM_LAYOUTRTL : 0), pt.x, pt.y, 0,
                              g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    switch (cmd) {
        case ID_REFRESH: SetEvent(g_refreshEvt); break;
        case ID_CLEAN_MEMORY: CleanMemory(); break;
        case ID_CLEAN_OPT_WORKING_SET: ToggleCleanupFlag(memory_cleanup::kWorkingSet); break;
        case ID_CLEAN_OPT_SYSTEM_FILE_CACHE: ToggleCleanupFlag(memory_cleanup::kSystemFileCache); break;
        case ID_CLEAN_OPT_STANDBY_PRIO0: ToggleCleanupFlag(memory_cleanup::kStandbyPriority0); break;
        case ID_CLEAN_OPT_MODIFIED_FILE_CACHE: ToggleCleanupFlag(memory_cleanup::kModifiedFileCache); break;
        case ID_CLEAN_OPT_REGISTRY_CACHE: ToggleCleanupFlag(memory_cleanup::kRegistryCache); break;
        case ID_CLEAN_OPT_COMBINE_LISTS: ToggleCleanupFlag(memory_cleanup::kCombineMemoryLists); break;
        case ID_CLEAN_OPT_MODIFIED_LIST: ToggleCleanupFlag(memory_cleanup::kModifiedList); break;
        case ID_CLEAN_OPT_STANDBY_LIST: ToggleCleanupFlag(memory_cleanup::kStandbyList); break;
        case ID_CLEAN_OPT_RESET: ResetCleanupMask(); break;
        case ID_AUTOSTART: SetAutostart(!AutostartEnabled()); break;
        case ID_HIDE_LAST_KNOWN: SetHideLastKnown(!g_hideLastKnown); break;
        case ID_WIDGET_BACKGROUND: SetWidgetBackground(!g_widgetBackground); break;
        case ID_MONITOR_ALL: SetWidgetMonitor(L"all"); break;
        case ID_LANG_AUTO: SetLanguage(L""); break;
        case ID_LANG_ADD: i18n::OpenUserFolder(); break;
        case ID_MONITOR_MAIN: SetWidgetMonitor(L"main"); break;
        case ID_BRAND_COLORS: SetBrandColors(!g_brandColors); break;
        case ID_STACKED: SetStacked(!g_stacked); break;
        case ID_MODE_WIDGET: SetMode(true); break;
        case ID_MODE_TRAY: SetMode(false); break;
        case ID_SUPPORT: ShellExecuteW(nullptr, L"open", L"https://github.com/sponsors/krisgfx9", nullptr, nullptr, SW_SHOWNORMAL); break;
        case ID_REPORT: report::Show(g_inst, g_hwnd); break;
        case ID_EXIT: DestroyWindow(g_hwnd); break;
        default:
            if (cmd >= ID_LANG_FIRST && cmd < ID_LANG_FIRST + languages.size()) {
                SetLanguage(languages[cmd - ID_LANG_FIRST].code);
            } else if (cmd >= ID_MONITOR_FIRST && cmd < ID_MONITOR_FIRST + monitors.size()) {
                SetWidgetMonitor(monitors[cmd - ID_MONITOR_FIRST].id);
            } else if (cmd >= ID_DEVICE_FIRST && cmd < ID_DEVICE_FIRST + keys.size() * DEV_STRIDE) {
                std::wstring key = keys[(cmd - ID_DEVICE_FIRST) / DEV_STRIDE];
                switch ((cmd - ID_DEVICE_FIRST) % DEV_STRIDE) {
                    case DEV_TOGGLE:
                        if (key == kMeterCpuKey) SetShowCpuUsage(!g_showCpuUsage);
                        else if (key == kMeterGpuKey) SetShowGpuUsage(!g_showGpuUsage);
                        else if (key == kMeterMemoryKey) SetShowMemoryUsage(!g_showMemoryUsage);
                        else ToggleHidden(key);
                        break;
                    case DEV_LEFT:   MoveEntry(key, -1); break;
                    case DEV_RIGHT:  MoveEntry(key, +1); break;
                    case DEV_TOGGLE_TEMP:
                        if (key == kMeterCpuKey) SetShowCpuTemp(!g_showCpuTemp);
                        else if (key == kMeterGpuKey) SetShowGpuTemp(!g_showGpuTemp);
                        break;
                }
            }
    }
}

// ---- worker thread ----------------------------------------------------------------------------

// `--demo`: one sample device of every brand instead of real ones, for screenshots and for checking the
// brand colors without owning the hardware. Keys, vendor ids and names are mixed on purpose, so every way
// of recognising a brand gets used.
bool g_demo = false;

std::vector<DeviceStatus> DemoDevices() {
    auto make = [](const wchar_t* key, const wchar_t* name, DeviceKind kind, int pct, unsigned short vid, bool charging) {
        DeviceStatus s;
        s.key = key;
        s.name = name;
        s.kind = kind;
        s.percent = pct;
        s.vid = vid;
        s.charging = charging;
        s.via = L"demo";
        return s;
    };
    return {
        make(L"razer:demo", L"Razer DeathAdder V3 Pro", DeviceKind::Mouse, 78, 0x1532, false),
        make(L"demo:logi", L"Logitech G PRO X 2 LIGHTSPEED", DeviceKind::Headset, 64, 0x046D, false),
        make(L"steelseries:demo", L"SteelSeries Arctis Nova 7", DeviceKind::Headset, 55, 0, false),
        make(L"hsc:1b1c:0a6b", L"Corsair HS80 RGB Wireless", DeviceKind::Headset, 81, 0x1B1C, false),
        make(L"hyperx:demo", L"HyperX Cloud III Wireless", DeviceKind::Headset, 47, 0, false),
        make(L"rog:demo", L"ROG Harpe Ace", DeviceKind::Mouse, 90, 0, false),
        make(L"zowie:demo", L"ZOWIE EC2-CW", DeviceKind::Mouse, 66, 0x04A5, false),
        make(L"bt:demo-ps", L"Wireless Controller", DeviceKind::Gamepad, 38, 0x054C, false),
        make(L"xbox:demo", L"Xbox Wireless Controller", DeviceKind::Gamepad, 72, 0x045E, false),
        make(L"bt:demo-buds", L"Galaxy Buds3 Pro", DeviceKind::Headset, 59, 0, false),
        make(L"airpods:demo", L"AirPods Pro", DeviceKind::Headset, 85, 0, false),
        make(L"jabra:demo", L"Jabra Evolve2 65", DeviceKind::Headset, 23, 0x0B0E, false),
        make(L"jbl:demo", L"JBL Quantum 910", DeviceKind::Headset, 70, 0x0ECB, false),
        make(L"coolermaster:demo", L"Cooler Master MM712", DeviceKind::Mouse, 12, 0x2516, false),
        make(L"steam:demo", L"Steam Controller", DeviceKind::Gamepad, 50, 0x28DE, true),
        make(L"bt:demo-plain", L"Bluetooth Headphones", DeviceKind::Headset, 100, 0, false),
    };
}

DWORD WINAPI Worker(LPVOID) {
    // At sign-in a USB receiver may enumerate before its wireless link is ready.
    constexpr DWORD startupPollDelays[] = { 3000, 7000, 15000 };
    size_t startupPoll = 0;
    HANDLE events[2] = { g_stopEvt, g_refreshEvt };
    for (;;) {
        std::vector<DeviceStatus> polled = g_demo ? DemoDevices() : PollAllDevices();
        AcquireSRWLockExclusive(&g_dataLock);
        g_pendingResults = std::move(polled);
        g_hasPendingResults = true;
        ReleaseSRWLockExclusive(&g_dataLock);
        PostMessageW(g_hwnd, WM_RESULTS, 0, 0);
        DWORD delay = POLL_INTERVAL_MS;
        if (startupPoll < ARRAYSIZE(startupPollDelays)) delay = startupPollDelays[startupPoll++];
        if (WaitForMultipleObjects(2, events, FALSE, delay) == WAIT_OBJECT_0) return 0;
    }
}

DWORD WINAPI UsageWorker(LPVOID) {
    SystemUsageSampler sampler;
    SystemUsage previous;
    while (WaitForSingleObject(g_stopEvt, USAGE_INTERVAL_MS) == WAIT_TIMEOUT) {
        SystemUsage usage = sampler.Read();
        if (usage.cpu == previous.cpu && usage.gpu == previous.gpu &&
            usage.systemTemperature == previous.systemTemperature && usage.gpuTemperature == previous.gpuTemperature &&
            usage.memory == previous.memory && usage.pagefile == previous.pagefile &&
            usage.memoryUsedMb == previous.memoryUsedMb && usage.memoryTotalMb == previous.memoryTotalMb)
            continue;
        previous = usage;
        AcquireSRWLockExclusive(&g_dataLock);
        g_pendingUsage = usage;
        g_hasPendingUsage = true;
        ReleaseSRWLockExclusive(&g_dataLock);
        if (!PostMessageW(g_hwnd, WM_USAGE, 0, 0)) break;
    }
    return 0;
}

void RefreshSoon(UINT ms) { SetTimer(g_hwnd, TIMER_DEBOUNCE, ms, nullptr); }

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == g_taskbarCreatedMsg && msg != 0) {  // Explorer restarted
        widget::Destroy();
        g_useWidget = false;
        ReAddAll();
        Reconcile();
        return 0;
    }
    switch (msg) {
        case WM_RESULTS: {
            std::vector<DeviceStatus> results;
            bool hasResults = false;
            AcquireSRWLockExclusive(&g_dataLock);
            if (g_hasPendingResults) {
                results = std::move(g_pendingResults);
                g_hasPendingResults = false;
                hasResults = true;
            }
            ReleaseSRWLockExclusive(&g_dataLock);
            if (hasResults) OnResults(results);
            return 0;
        }
        case WM_USAGE: {
            SystemUsage usage;
            bool hasUsage = false;
            AcquireSRWLockExclusive(&g_dataLock);
            if (g_hasPendingUsage) {
                usage = g_pendingUsage;
                g_hasPendingUsage = false;
                hasUsage = true;
            }
            ReleaseSRWLockExclusive(&g_dataLock);
            if (hasUsage) {
                g_usage = usage;
                if (g_useWidget) UpdateWidget();
                else UpdateUsageTray();
            }
            return 0;
        }
        case WM_TRAY:
            switch (LOWORD(lp)) {
                case WM_CONTEXTMENU:
                case NIN_KEYSELECT: ShowMenu(); break;
                case WM_LBUTTONUP:
                case NIN_SELECT: {
                    // Shell versions may deliver a mouse-up and a selection for one click.
                    static ULONGLONG nextClick = 0;
                    const ULONGLONG now = GetTickCount64();
                    if (now >= nextClick) {
                        nextClick = now + GetDoubleClickTime();
                        CleanMemory();
                    }
                    break;
                }
            }
            return 0;
        case WM_WIDGET_CLICK:
            if (wp == WM_LBUTTONUP) CleanMemory();
            if (wp == WM_RBUTTONUP) ShowMenu();
            return 0;
        case WM_CLEANUP_COMPLETE:
            memory_cleanup::Finish(h);
            return 0;
        case WM_ENDSESSION:  // sign-out / shutdown / installer restart manager
            if (wp) DestroyWindow(h);
            return 0;
        case WM_DEVICECHANGE:
            if (wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) RefreshSoon(2500);
            return TRUE;
        case WM_POWERBROADCAST:
            if (wp == PBT_APMRESUMEAUTOMATIC) RefreshSoon(5000);
            return TRUE;
        case WM_TIMER:
            if (wp == TIMER_DEBOUNCE) { KillTimer(h, TIMER_DEBOUNCE); SetEvent(g_refreshEvt); }
            if (wp == TIMER_WIDGET) Reconcile();
            return 0;
        case WM_SETTINGCHANGE:
            if (lp && !lstrcmpW((LPCWSTR)lp, L"ImmersiveColorSet")) {
                bool light = ReadLightTaskbar();
                if (light != g_lightTaskbar) { g_lightTaskbar = light; ApplyMenuTheme(light); RedrawAll(); widget::SetLightTheme(light); }
            }
            return 0;
        case WM_DESTROY:
            KillTimer(h, TIMER_WIDGET);
            memory_cleanup::Close();
            widget::Destroy();
            SetEvent(g_stopEvt);
            if (g_worker) WaitForSingleObject(g_worker, 5000);
            if (g_usageWorker) WaitForSingleObject(g_usageWorker, 5000);
            for (auto& [k, e] : g_entries) {
                if (e.added) TrayDelete(e.uid);
                if (e.icon) DestroyIcon(e.icon);
            }
            if (g_usageTrayAdded) TrayDelete(USAGE_TRAY_ID);
            if (g_usageTrayIcon) DestroyIcon(g_usageTrayIcon);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// `WirelessBattery.exe --list` prints what it finds, `--dump` every HID collection.
int ListToConsole(bool dump) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    auto write = [&](const std::wstring& s) {
        int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
        std::string u(n, 0);
        WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), u.data(), n, nullptr, nullptr);
        DWORD w;
        WriteFile(out, u.data(), (DWORD)u.size(), &w, nullptr);
    };
    if (dump) {
        // Also saved to a file: PowerShell does not wait for this windowed exe, so console output can end up
        // after the prompt or get lost, and a double-click has no console at all.
        std::wstring text = DumpHidCollections();
        wchar_t path[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, path);
        wcscat_s(path, L"WirelessBattery-dump.txt");
        HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            std::wstring crlf;
            for (wchar_t ch : text) crlf += ch == L'\n' ? std::wstring(L"\r\n") : std::wstring(1, ch);
            int n = WideCharToMultiByte(CP_UTF8, 0, crlf.c_str(), (int)crlf.size(), nullptr, 0, nullptr, nullptr);
            std::string u = "\xEF\xBB\xBF" + std::string(n, 0);  // UTF-8 byte order mark, so Notepad shows it right
            WideCharToMultiByte(CP_UTF8, 0, crlf.c_str(), (int)crlf.size(), u.data() + 3, n, nullptr, nullptr);
            DWORD w;
            WriteFile(f, u.data(), (DWORD)u.size(), &w, nullptr);
            CloseHandle(f);
        }
        if (out && out != INVALID_HANDLE_VALUE) {
            write(text);
            write(std::wstring(L"\nAlso saved to ") + path + L"\n");
        } else {
            ShellExecuteW(nullptr, L"open", path, nullptr, nullptr, SW_SHOWNORMAL);  // no console: show the file
        }
        return 0;
    }
    auto list = PollAllDevices();
    if (list.empty()) write(L"No devices with battery info found.\n");
    for (auto& s : list) {
        Accent accent = BrandOf(s);
        std::wstring line = s.name + L"  [" + s.via + L"]  " +
                            (accent != Accent::None ? L"{" + std::wstring(StyleOf(accent).name) + L"}  " : L"");
        if (!s.connected) line += L"off / not connected";
        else if (s.asleep) line += L"asleep";
        else if (!s.levelText.empty()) line += s.levelText;
        else if (s.percent >= 0) line += std::to_wstring(s.percent) + L"%";
        else line += L"unknown";
        if (!s.detail.empty()) line += L" (" + s.detail + L")";
        if (s.charging) line += L", charging";
        if (s.millivolts) line += L", " + std::to_wstring(s.millivolts) + L" mV";
        write(line + L"   (" + s.key + L")\n");
    }
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmdLine, int) {
    if (cmdLine && wcsstr(cmdLine, L"--list")) return ListToConsole(false);
    if (cmdLine && wcsstr(cmdLine, L"--dump")) return ListToConsole(true);
    if (cmdLine && wcsstr(cmdLine, L"--report")) {  // the "Request support for a device" window on its own
        i18n::Init();
        report::Show(inst, nullptr);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (report::PreTranslate(&msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return 0;
    }
    if (cmdLine && wcsstr(cmdLine, L"--quit")) {  // used by the installer before upgrading/uninstalling
        if (HWND w = FindWindowW(L"WirelessBatteryWnd", nullptr)) {
            PostMessageW(w, WM_CLOSE, 0, 0);
            for (int i = 0; i < 50 && FindWindowW(L"WirelessBatteryWnd", nullptr); i++) Sleep(100);
        }
        return 0;
    }
    g_inst = inst;
    g_demo = cmdLine && wcsstr(cmdLine, L"--demo");

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\WirelessBatteryTray");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    g_lightTaskbar = ReadLightTaskbar();
    ApplyMenuTheme(g_lightTaskbar);
    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"WirelessBatteryWnd";
    RegisterClassExW(&wc);
    // A hidden top-level window (not message-only) so it receives the TaskbarCreated broadcast.
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, kAppName, WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;

    DEV_BROADCAST_DEVICEINTERFACE_W filter{ sizeof(filter) };
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = GUID_DEVINTERFACE_HID;
    HDEVNOTIFY notify = RegisterDeviceNotificationW(g_hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);

    g_refreshEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_stopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_wantWidget = LoadWidgetMode();
    g_hideLastKnown = LoadHideLastKnown();
    g_widgetBackground = LoadWidgetBackground();
    g_brandColors = LoadBrandColors();
    g_stacked = LoadStacked();
    g_showCpuUsage = LoadShowCpuUsage();
    g_showGpuUsage = LoadShowGpuUsage();
    g_showMemoryUsage = LoadShowMemoryUsage();
    g_showCpuTemp = LoadShowCpuTemp();
    g_showGpuTemp = LoadShowGpuTemp();
    g_cleanupMask = LoadCleanupMask();
    widget::SetStacked(g_stacked);
    widget::SetBackground(g_widgetBackground);  // remembered by the widget across re-creation
    i18n::Init();
    g_widgetMonitor = LoadWidgetMonitor();
    widget::SetMonitorChoice(g_widgetMonitor);
    LoadHidden();
    LoadOrder();
    Reconcile();
    UpdateUsageTray();
    SetTimer(g_hwnd, TIMER_WIDGET, 1000, nullptr);
    g_worker = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    g_usageWorker = CreateThread(nullptr, 0, UsageWorker, nullptr, 0, nullptr);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (report::PreTranslate(&m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (notify) UnregisterDeviceNotification(notify);
    if (g_worker) CloseHandle(g_worker);
    if (g_usageWorker) CloseHandle(g_usageWorker);
    ReleaseMutex(mutex);
    return 0;
}
