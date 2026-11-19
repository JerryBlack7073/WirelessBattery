#pragma once

#include <windows.h>

namespace memory_cleanup::pipe_io {

// FILE_APPEND_DATA also grants the right to create another pipe server instance.
// The client access and the interactive user's ACE must never include that bit.
inline constexpr DWORD kClientAccess = FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE;
static_assert(kClientAccess == 0x00100083);

class Overlapped {
public:
    Overlapped() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~Overlapped() { if (event_) CloseHandle(event_); }
    Overlapped(const Overlapped&) = delete;
    Overlapped& operator=(const Overlapped&) = delete;

    explicit operator bool() const { return event_ != nullptr; }

    DWORD Connect(HANDLE pipe, HANDLE stop) {
        OVERLAPPED io = Begin();
        DWORD bytes = 0;
        if (ConnectNamedPipe(pipe, &io)) return ERROR_SUCCESS;
        const DWORD error = GetLastError();
        if (error == ERROR_PIPE_CONNECTED) return ERROR_SUCCESS;
        return Complete(pipe, io, error, bytes, INFINITE, stop);
    }

    DWORD Read(HANDLE pipe, void* data, DWORD size, DWORD& bytes, DWORD timeout, HANDLE stop = nullptr) {
        OVERLAPPED io = Begin();
        if (ReadFile(pipe, data, size, &bytes, &io)) return ERROR_SUCCESS;
        return Complete(pipe, io, GetLastError(), bytes, timeout, stop);
    }

    DWORD Write(HANDLE pipe, const void* data, DWORD size, DWORD& bytes, DWORD timeout, HANDLE stop = nullptr) {
        OVERLAPPED io = Begin();
        if (WriteFile(pipe, data, size, &bytes, &io)) return ERROR_SUCCESS;
        return Complete(pipe, io, GetLastError(), bytes, timeout, stop);
    }

private:
    OVERLAPPED Begin() const {
        ResetEvent(event_);
        OVERLAPPED io{};
        io.hEvent = event_;
        return io;
    }

    static DWORD Complete(HANDLE pipe, OVERLAPPED& io, DWORD error, DWORD& bytes, DWORD timeout, HANDLE stop) {
        if (error != ERROR_IO_PENDING) return error;

        const HANDLE events[] = {io.hEvent, stop};
        const DWORD wait = WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout);
        if (wait == WAIT_OBJECT_0) {
            return GetOverlappedResult(pipe, &io, &bytes, FALSE) ? ERROR_SUCCESS : GetLastError();
        }

        error = wait == WAIT_FAILED ? GetLastError() :
                wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED;
        CancelIoEx(pipe, &io);
        // The kernel may still reference the buffer and OVERLAPPED until completion.
        GetOverlappedResult(pipe, &io, &bytes, TRUE);
        return error;
    }

    HANDLE event_;
};

}  // namespace memory_cleanup::pipe_io
