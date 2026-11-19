#include "memory_cleanup.h"

#include <shellapi.h>

#include <atomic>
#include <cwchar>
#include <string>

#include "cleanup/pipe_io.h"
#include "cleanup/protocol.h"
#include "i18n.h"

namespace memory_cleanup {
namespace {

using namespace protocol;

constexpr wchar_t kTitle[] = L"Wireless Battery";
constexpr DWORD kConnectTimeoutMs = 1500;
constexpr DWORD kReplyTimeoutMs = 45000;

enum class Exchange { ReplyReceived, Busy, Unavailable };

struct CleanupTask {
    HWND owner = nullptr;
    UINT completedMessage = 0;
    DWORD mask = 0;
    Exchange exchange = Exchange::Unavailable;
    Reply reply;
};

CleanupTask g_task;
HANDLE g_thread;
std::atomic<bool> g_taskReady{false};
ULONGLONG g_nextHint;

bool IsServicePipe(HANDLE pipe) {
    ULONG pipePid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &pipePid) || !pipePid) return false;

    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) return false;
    const SC_HANDLE service = OpenServiceW(manager, kServiceName, SERVICE_QUERY_STATUS);
    CloseServiceHandle(manager);
    if (!service) return false;

    SERVICE_STATUS_PROCESS status{};
    DWORD used = 0;
    const BOOL queried = QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
        reinterpret_cast<BYTE*>(&status), sizeof(status), &used);
    CloseServiceHandle(service);
    return queried && status.dwCurrentState == SERVICE_RUNNING && status.dwProcessId == pipePid;
}

Exchange SendRequest(DWORD mask, Reply& reply) {
    // The service does not impersonate the client. Limit access to the client's
    // token even if another process has opened a server on the same name.
    const auto openPipe = [] {
        return CreateFileW(kPipeName, pipe_io::kClientAccess, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    };
    HANDLE pipe = openPipe();
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (!WaitNamedPipeW(kPipeName, kConnectTimeoutMs))
            return GetLastError() == ERROR_SEM_TIMEOUT ? Exchange::Busy : Exchange::Unavailable;
        pipe = openPipe();
    }
    if (pipe == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_PIPE_BUSY ? Exchange::Busy : Exchange::Unavailable;

    pipe_io::Overlapped io;
    const Request request = MakeRequest(mask);
    DWORD bytes = 0;
    const bool received = io && IsServicePipe(pipe) &&
        io.Write(pipe, &request, sizeof(request), bytes, kConnectTimeoutMs) == ERROR_SUCCESS &&
        bytes == sizeof(request) &&
        io.Read(pipe, &reply, sizeof(reply), bytes, kReplyTimeoutMs) == ERROR_SUCCESS &&
        bytes == sizeof(reply) && reply.version == kVersion;
    CloseHandle(pipe);
    return received ? Exchange::ReplyReceived : Exchange::Unavailable;
}

DWORD WINAPI CleanupWorker(void*) {
    const HWND owner = g_task.owner;
    const UINT completedMessage = g_task.completedMessage;
    g_task.exchange = SendRequest(g_task.mask, g_task.reply);
    g_taskReady.store(true, std::memory_order_release);
    PostMessageW(owner, completedMessage, 0, 0);
    return 0;
}

std::wstring FormatBytes(ULONGLONG bytes) {
    constexpr double kGiB = 1024.0 * 1024.0 * 1024.0;
    constexpr ULONGLONG kMiB = 1024ULL * 1024ULL;
    if (bytes >= 1024ULL * kMiB) {
        wchar_t buf[64]{};
        swprintf_s(buf, L"%.2f GB", static_cast<double>(bytes) / kGiB);
        return buf;
    }
    if (bytes >= kMiB || bytes == 0) {
        return std::to_wstring(bytes / kMiB) + L" MB";
    }
    return std::to_wstring(bytes / 1024ULL) + L" KB";
}

constexpr UINT kNotifyCallbackMsg = WM_APP + 10;
constexpr UINT_PTR kNotifyPollTimer = 1;
constexpr UINT kNotifyPollIntervalMs = 250;
constexpr ULONGLONG kNotifyDisplayHoldMs = 7000;
constexpr ULONGLONG kNotifyQueueTimeoutMs = 15000;
constexpr UINT kNotifyIconId = 0x57424D43;  // 'WBMC'

struct NotifyWaitState {
    ULONGLONG startTick = 0;
    ULONGLONG shownTick = 0;
    bool shown = false;
    bool delivered = false;
    bool done = false;
};

void CopyTruncated(wchar_t* dst, size_t cap, const std::wstring& src) {
    if (!cap) return;
    const size_t n = src.size() < cap - 1 ? src.size() : cap - 1;
    wmemcpy(dst, src.c_str(), n);
    dst[n] = L'\0';
}

LRESULT CALLBACK NotifyWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* state = reinterpret_cast<NotifyWaitState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == kNotifyCallbackMsg && state) {
        const UINT evt = LOWORD(lp);
        if (evt == NIN_BALLOONSHOW) {
            state->shown = true;
            state->delivered = true;
            state->shownTick = GetTickCount64();
            return 0;
        }
        if (evt == NIN_BALLOONUSERCLICK || evt == NIN_BALLOONTIMEOUT || evt == NIN_BALLOONHIDE) {
            state->delivered = true;
            state->done = true;
            PostQuitMessage(0);
            return 0;
        }
    } else if (msg == WM_TIMER && wp == kNotifyPollTimer && state) {
        const ULONGLONG now = GetTickCount64();
        const bool expired = state->shown ? (now - state->shownTick >= kNotifyDisplayHoldMs)
                                          : (now - state->startTick >= kNotifyQueueTimeoutMs);
        if (expired) {
            state->done = true;
            PostQuitMessage(0);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool ShowWindowsNotification(const std::wstring& title, const std::wstring& body, DWORD infoFlags) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static const wchar_t* kNotifyClass = L"WirelessBatteryNotifyWnd";
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = NotifyWndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kNotifyClass;
    RegisterClassExW(&wc);

    HWND wnd = CreateWindowExW(0, kNotifyClass, kTitle, 0, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!wnd) return false;

    NotifyWaitState state{};
    state.startTick = GetTickCount64();
    SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));

    HICON icon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!icon) icon = LoadIconW(nullptr, IDI_INFORMATION);

    NOTIFYICONDATAW nid{ sizeof(nid) };
    nid.hWnd = wnd;
    nid.uID = kNotifyIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_INFO | NIF_SHOWTIP;
    nid.uCallbackMessage = kNotifyCallbackMsg;
    nid.hIcon = icon;
    CopyTruncated(nid.szTip, ARRAYSIZE(nid.szTip), kTitle);
    CopyTruncated(nid.szInfoTitle, ARRAYSIZE(nid.szInfoTitle), title);
    CopyTruncated(nid.szInfo, ARRAYSIZE(nid.szInfo), body);
    nid.dwInfoFlags = infoFlags;

    const bool added = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    if (!added) {
        DestroyWindow(wnd);
        return false;
    }

    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);

    const UINT_PTR timerId = SetTimer(wnd, kNotifyPollTimer, kNotifyPollIntervalMs, nullptr);
    if (!timerId) {
        NOTIFYICONDATAW del{ sizeof(del) };
        del.hWnd = wnd;
        del.uID = kNotifyIconId;
        Shell_NotifyIconW(NIM_DELETE, &del);
        DestroyWindow(wnd);
        return false;
    }

    while (!state.done) {
        const ULONGLONG now = GetTickCount64();
        const bool expired = state.shown ? (now - state.shownTick >= kNotifyDisplayHoldMs)
                                         : (now - state.startTick >= kNotifyQueueTimeoutMs);
        if (expired) break;

        const DWORD waitRes = MsgWaitForMultipleObjects(0, nullptr, FALSE, kNotifyPollIntervalMs, QS_ALLINPUT);
        if (waitRes == WAIT_FAILED) break;

        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                state.done = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    KillTimer(wnd, kNotifyPollTimer);
    NOTIFYICONDATAW del{ sizeof(del) };
    del.hWnd = wnd;
    del.uID = kNotifyIconId;
    Shell_NotifyIconW(NIM_DELETE, &del);
    DestroyWindow(wnd);
    // Only report success if the notification was actually shown or interacted with before timeout.
    return state.delivered;
}

void ShowFallbackMessageBox(HWND owner, const std::wstring& title, const std::wstring& body, UINT fallbackIcon) {
    std::wstring fallback = !title.empty() ? title + L"\n\n" + body : body;
    MessageBoxW(owner, fallback.c_str(), kTitle, MB_OK | fallbackIcon | MB_SETFOREGROUND);
}

void Notify(HWND owner, const wchar_t* title, const std::wstring& body, DWORD infoFlags, UINT fallbackIcon) {
    const std::wstring titleStr = (title && *title) ? title : kTitle;
    if (owner) {
        // Keep the notification available without blocking the tray window.
        struct AsyncPayload {
            std::wstring title;
            std::wstring body;
            DWORD infoFlags;
            UINT fallbackIcon;
        };
        auto* payload = new AsyncPayload{ titleStr, body, infoFlags, fallbackIcon };
        HANDLE thread = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
            auto* data = static_cast<AsyncPayload*>(p);
            if (!ShowWindowsNotification(data->title, data->body, data->infoFlags)) {
                ShowFallbackMessageBox(nullptr, data->title, data->body, data->fallbackIcon);
            }
            delete data;
            return 0;
        }, payload, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
            return;
        }
        delete payload;
    }

    ShowFallbackMessageBox(owner, titleStr, body, fallbackIcon);
}

void Hint(HWND owner, const wchar_t* message, bool warning = false) {
    const ULONGLONG now = GetTickCount64();
    if (now < g_nextHint) return;
    g_nextHint = now + kCooldownMs;
    Notify(owner, kTitle, T(message), warning ? NIIF_WARNING : NIIF_INFO,
           warning ? MB_ICONWARNING : MB_ICONINFORMATION);
}

void ShowResult(HWND owner, const Reply& reply) {
    const wchar_t* title = reply.status == Status::Complete ? L"Memory cleanup complete."
                         : reply.status == Status::Partial ? L"Memory cleanup partially completed."
                                                          : L"Windows could not clean memory.";
    std::wstring before = L"--", after = L"--", change = L"--";
    if (reply.memoryStatsValid) {
        const auto beforeBytes = reply.availableBeforeBytes;
        const auto afterBytes = reply.availableAfterBytes;
        before = FormatBytes(beforeBytes);
        after = FormatBytes(afterBytes);
        if (afterBytes > beforeBytes) change = L"+" + FormatBytes(afterBytes - beforeBytes);
        else if (afterBytes < beforeBytes) change = L"-" + FormatBytes(beforeBytes - afterBytes);
        else change = FormatBytes(0);
    }
    std::wstring body = TF(L"Available memory change  {memory}", {{L"memory", change}});
    body += L"\n" + TF(L"Available before cleanup  {memory}", {{L"memory", before}});
    body += L"\n" + TF(L"Available after cleanup  {memory}", {{L"memory", after}});
    if (reply.volumeError != ERROR_SUCCESS)
        body += L"\n" + TF(L"Volume cache error  {code}", {{L"code", std::to_wstring(reply.volumeError)}});
    const bool complete = reply.status == Status::Complete;
    Notify(owner, T(title), body, complete ? NIIF_INFO : NIIF_WARNING,
           complete ? MB_ICONINFORMATION : MB_ICONWARNING);
}

}  // namespace

bool IsFullInstallation() {
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return false;
    executable.resize(length);
    const size_t slash = executable.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    const std::wstring directory = executable.substr(0, slash + 1);
    const auto markerExists = [&](const wchar_t* name) {
        const DWORD attrs = GetFileAttributesW((directory + name).c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
    };
    return markerExists(L"WirelessBattery.full-install") && !markerExists(L"WirelessBattery.monitor-only");
}

void Start(HWND owner, UINT completedMessage, DWORD mask) {
    if (g_thread) return;
    if (!IsFullInstallation()) {
        Hint(owner, L"Install all features of Wireless Battery to use memory cleanup.");
        return;
    }
    mask &= kAllMask;
    if (!mask) {
        Hint(owner, L"Select at least one memory cleanup option.");
        return;
    }
    g_task = {owner, completedMessage, mask, Exchange::Unavailable, {}};
    g_taskReady.store(false, std::memory_order_relaxed);
    g_thread = CreateThread(nullptr, 0, CleanupWorker, nullptr, 0, nullptr);
    if (!g_thread) Hint(owner, L"Could not start memory cleanup.", true);
}

void Finish(HWND owner) {
    if (!g_thread || !g_taskReady.load(std::memory_order_acquire)) return;
    Close();
    if (g_task.exchange == Exchange::Busy) {
        Hint(owner, L"Memory cleanup is already running.");
        return;
    }
    if (g_task.exchange == Exchange::ReplyReceived) {
        switch (g_task.reply.status) {
            case Status::Complete:
            case Status::Partial:
            case Status::Failed:
                ShowResult(owner, g_task.reply);
                return;
            case Status::RateLimited:
                Hint(owner, L"Please wait at least 5 seconds between memory cleanups.");
                return;
            case Status::InvalidRequest:
                break;
        }
    }
    Hint(owner, L"Cannot connect to the memory cleanup service. Run the installer again to repair it.", true);
}

void Close() {
    if (g_thread) CloseHandle(g_thread);
    g_thread = nullptr;
}

}  // namespace memory_cleanup
