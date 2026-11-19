#include "pipe_io.h"
#include "protected_path.h"
#include "protocol.h"

#include <sddl.h>

#include <cwchar>

namespace {

using namespace memory_cleanup;
using namespace memory_cleanup::protocol;

constexpr DWORD kClientIoTimeoutMs = 2000;
// Local interactive users can exchange data. They cannot create pipe instances.
constexpr wchar_t kPipeSecurity[] = L"D:P(D;;GA;;;NU)(D;;GA;;;AN)(A;;GA;;;SY)(A;;0x00100083;;;IU)S:(ML;;NW;;;ME)";

SERVICE_STATUS_HANDLE g_status;
HANDLE g_stop;

void ReportStatus(DWORD state, DWORD error = ERROR_SUCCESS) {
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = error;
    if (state == SERVICE_RUNNING) status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) {
        status.dwCheckPoint = 1;
        status.dwWaitHint = 30000;
    }
    SetServiceStatus(g_status, &status);
}

void LogMessage(const wchar_t* message) {
    const HANDLE log = RegisterEventSourceW(nullptr, kServiceName);
    if (!log) return;
    ReportEventW(log, EVENTLOG_ERROR_TYPE, 0, 1, nullptr, 1, 0, &message, nullptr);
    DeregisterEventSource(log);
}

HANDLE CreateCleanupPipe(DWORD& error) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            kPipeSecurity, SDDL_REVISION_1, &descriptor, nullptr)) {
        error = GetLastError();
        return INVALID_HANDLE_VALUE;
    }
    SECURITY_ATTRIBUTES security{sizeof(security), descriptor, FALSE};
    const HANDLE pipe = CreateNamedPipeW(kPipeName,
        PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, sizeof(Reply), sizeof(Request), kClientIoTimeoutMs, &security);
    error = pipe == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    LocalFree(descriptor);
    return pipe;
}

Reply RunCleanup(DWORD mask) {
    const ExecutionResult run = Execute(mask);
    const bool allSucceeded = run.succeededSteps > 0 && run.partialSteps == 0 &&
                              run.succeededSteps + run.skippedSteps == run.totalSteps;
    const bool anySucceeded = run.succeededSteps > 0 || run.partialSteps > 0;
    Reply reply;
    reply.status = allSucceeded ? Status::Complete : anySucceeded ? Status::Partial : Status::Failed;
    reply.availableBeforeBytes = run.availableBeforeBytes;
    reply.availableAfterBytes = run.availableAfterBytes;
    reply.memoryStatsValid = run.memoryStatsValid;
    reply.succeededMask = run.succeededMask;
    reply.skippedMask = run.skippedMask;
    reply.volumeError = run.volumeReport.lastError;
    if (!allSucceeded) {
        wchar_t message[256]{};
        swprintf_s(message, L"Memory cleanup: requested=0x%02lX succeeded=0x%02lX skipped=0x%02lX "
                            L"volumes flushed=%d volume error=%lu.",
            run.requestedMask, run.succeededMask, run.skippedMask, run.volumeReport.flushed,
            run.volumeReport.lastError);
        LogMessage(message);
    }
    return reply;
}

void HandleClient(HANDLE pipe, pipe_io::Overlapped& io, ULONGLONG& nextCleanup) {
    Request request{};
    DWORD received = 0;
    const DWORD read = io.Read(pipe, &request, sizeof(request), received, kClientIoTimeoutMs, g_stop);
    if (read != ERROR_SUCCESS && read != ERROR_MORE_DATA) return;
    if (WaitForSingleObject(g_stop, 0) == WAIT_OBJECT_0) return;

    Reply reply;
    const DWORD mask = read == ERROR_SUCCESS && received == sizeof(request) ? DecodeRequest(request) : 0;
    if (mask) {
        if (GetTickCount64() < nextCleanup) {
            reply.status = Status::RateLimited;
        } else {
            reply = RunCleanup(mask);
            nextCleanup = GetTickCount64() + kCooldownMs;
        }
    }
    DWORD written = 0;
    if (io.Write(pipe, &reply, sizeof(reply), written, kClientIoTimeoutMs, g_stop) == ERROR_SUCCESS &&
        written == sizeof(reply)) {
        // The client closes after reading the reply. Bound the wait so a client
        // withholding its read or close cannot keep the pipe indefinitely.
        BYTE unused = 0;
        io.Read(pipe, &unused, sizeof(unused), received, kClientIoTimeoutMs, g_stop);
    }
}

DWORD RunService() {
    if (!EnableCleanupPrivileges()) return ERROR_PRIVILEGE_NOT_HELD;
    pipe_io::Overlapped io;
    if (!io) return GetLastError();
    DWORD error = ERROR_SUCCESS;
    const HANDLE pipe = CreateCleanupPipe(error);
    if (pipe == INVALID_HANDLE_VALUE) return error;

    ReportStatus(SERVICE_RUNNING);
    ULONGLONG nextCleanup = 0;
    while (WaitForSingleObject(g_stop, 0) != WAIT_OBJECT_0) {
        const DWORD connect = io.Connect(pipe, g_stop);
        if (connect == ERROR_SUCCESS) {
            HandleClient(pipe, io, nextCleanup);
        } else if (connect != ERROR_NO_DATA && connect != ERROR_BROKEN_PIPE) {
            if (connect != ERROR_OPERATION_ABORTED) error = connect;
            break;
        }
        DisconnectNamedPipe(pipe);
    }
    CloseHandle(pipe);
    return error;
}

DWORD WINAPI Control(DWORD control, DWORD, void*, void*) {
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        ReportStatus(SERVICE_STOP_PENDING);
        SetEvent(g_stop);
        return NO_ERROR;
    }
    return control == SERVICE_CONTROL_INTERROGATE ? NO_ERROR : ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI ServiceMain(DWORD, PWSTR*) {
    g_status = RegisterServiceCtrlHandlerExW(kServiceName, Control, nullptr);
    if (!g_status) return;
    ReportStatus(SERVICE_START_PENDING);
    const DWORD error = RunService();
    if (error != ERROR_SUCCESS) {
        wchar_t message[128]{};
        swprintf_s(message, L"Memory cleanup service stopped with Windows error %lu.", error);
        LogMessage(message);
    }
    ReportStatus(SERVICE_STOPPED, error);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR commandLine, int) {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    // Setup calls these read-only checks on a copy extracted from its own package.
    if (wcscmp(commandLine, L"--check-install-path") == 0)
        return memory_cleanup::IsServiceInstallPathProtected(false) ? 0 : ERROR_ACCESS_DENIED;
    if (wcscmp(commandLine, L"--check-installed-binary") == 0)
        return memory_cleanup::IsServiceInstallPathProtected(true) ? 0 : ERROR_ACCESS_DENIED;

    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_stop) return static_cast<int>(GetLastError());
    wchar_t name[] = L"WirelessBatteryCleanup";
    SERVICE_TABLE_ENTRYW services[] = {{name, ServiceMain}, {nullptr, nullptr}};
    const DWORD error = StartServiceCtrlDispatcherW(services) ? ERROR_SUCCESS : GetLastError();
    CloseHandle(g_stop);
    return static_cast<int>(error);
}
