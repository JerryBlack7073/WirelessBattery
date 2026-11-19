#include "memory_cleanup.h"

#include <string>

namespace memory_cleanup {
namespace {

constexpr ULONG kSystemMemoryListInformation = 80;
constexpr ULONG kSystemFileCacheInformationEx = 81;
constexpr ULONG kSystemCombinePhysicalMemoryInformation = 130;
constexpr ULONG kSystemRegistryReconciliationInformation = 155;

enum class MemoryListAction : ULONG {
    TrimWorkingSets = 2,
    FlushModifiedList = 3,
    PurgeStandbyList = 4,
    PurgePriorityZeroStandby = 5,
};

struct SystemFileCacheInformation {
    SIZE_T currentSize;
    SIZE_T peakSize;
    ULONG pageFaultCount;
    SIZE_T minimumWorkingSet;
    SIZE_T maximumWorkingSet;
    SIZE_T currentSizeIncludingTransitionInPages;
    SIZE_T peakSizeIncludingTransitionInPages;
    ULONG transitionRePurposeCount;
    ULONG flags;
};

struct MemoryCombineInformationEx {
    HANDLE handle;
    ULONG_PTR pagesCombined;
    ULONG flags;
};

#if defined(_WIN64)
static_assert(sizeof(SystemFileCacheInformation) == 64, "Unexpected SystemFileCacheInformation size on x64");
static_assert(sizeof(MemoryCombineInformationEx) == 24, "Unexpected MemoryCombineInformationEx size on x64");
#endif

using SetSystemInformation = LONG (NTAPI*)(ULONG, PVOID, ULONG);

bool EnablePrivilege(HANDLE token, const wchar_t* name) {
    TOKEN_PRIVILEGES request{};
    if (!LookupPrivilegeValueW(nullptr, name, &request.Privileges[0].Luid)) return false;
    request.PrivilegeCount = 1;
    request.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    return AdjustTokenPrivileges(token, FALSE, &request, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
}

bool RunMemoryListAction(SetSystemInformation setInfo, MemoryListAction action) {
    return setInfo && setInfo(kSystemMemoryListInformation, &action, sizeof(action)) >= 0;
}

bool FlushSystemFileCache(SetSystemInformation setInfo) {
    constexpr SIZE_T flushCache = static_cast<SIZE_T>(-1);
    if (setInfo) {
        SystemFileCacheInformation info{};
        info.minimumWorkingSet = flushCache;
        info.maximumWorkingSet = flushCache;
        if (setInfo(kSystemFileCacheInformationEx, &info, sizeof(info)) >= 0) return true;
    }
    // Fallback to the Win32 wrapper; passing -1 for both sizes requests a flush while preserving limits.
    return SetSystemFileCacheSize(flushCache, flushCache, 0) != FALSE;
}

VolumeFlushReport FlushVolumeCaches() {
    VolumeFlushReport report{};
    wchar_t volumeName[MAX_PATH]{};
    HANDLE find = FindFirstVolumeW(volumeName, ARRAYSIZE(volumeName));
    if (find == INVALID_HANDLE_VALUE) {
        report.enumFailed = true;
        report.lastError = GetLastError();
        report.status = VolumeFlushStatus::Failed;
        return report;
    }

    for (;;) {
        const UINT driveType = GetDriveTypeW(volumeName);
        if (driveType != DRIVE_FIXED && driveType != DRIVE_REMOVABLE && driveType != DRIVE_RAMDISK) {
            ++report.skipped;
        } else {
            // Distinguish a confirmed unmounted volume (hasPath && pathLen <= 2) from a mount-query failure.
            DWORD pathLen = 0;
            wchar_t pathProbe[4]{};
            SetLastError(ERROR_SUCCESS);
            const BOOL hasPath = GetVolumePathNamesForVolumeNameW(volumeName, pathProbe, ARRAYSIZE(pathProbe), &pathLen);
            const DWORD pathErr = GetLastError();
            if (!hasPath && pathErr != ERROR_MORE_DATA) {
                ++report.applicable;
                ++report.queryFailed;
                report.lastError = pathErr ? pathErr : ERROR_GEN_FAILURE;
            } else if (pathLen <= 2) {
                ++report.skipped;
            } else {
                DWORD fsFlags = 0;
                if (!GetVolumeInformationW(volumeName, nullptr, 0, nullptr, nullptr, &fsFlags, nullptr, 0)) {
                    const DWORD infoErr = GetLastError();
                    ++report.applicable;
                    ++report.queryFailed;
                    report.lastError = infoErr ? infoErr : ERROR_GEN_FAILURE;
                } else if ((fsFlags & FILE_READ_ONLY_VOLUME) != 0) {
                    ++report.skipped;
                } else {
                    ++report.applicable;
                    std::wstring devicePath(volumeName);
                    if (!devicePath.empty() && devicePath.back() == L'\\') devicePath.pop_back();

                    HANDLE volume = CreateFileW(
                        devicePath.c_str(),
                        FILE_WRITE_DATA | SYNCHRONIZE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr,
                        OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL,
                        nullptr);
                    if (volume == INVALID_HANDLE_VALUE) {
                        ++report.openFailed;
                        report.lastError = GetLastError();
                    } else {
                        if (FlushFileBuffers(volume)) {
                            ++report.flushed;
                        } else {
                            ++report.flushFailed;
                            report.lastError = GetLastError();
                        }
                        CloseHandle(volume);
                    }
                }
            }
        }

        if (!FindNextVolumeW(find, volumeName, ARRAYSIZE(volumeName))) {
            const DWORD err = GetLastError();
            if (err != ERROR_NO_MORE_FILES) {
                report.enumFailed = true;
                report.lastError = err;
            }
            break;
        }
    }

    FindVolumeClose(find);

    const bool anyError = report.enumFailed || report.queryFailed > 0 || report.openFailed > 0 || report.flushFailed > 0;
    if (!anyError && report.applicable == 0) {
        report.status = VolumeFlushStatus::NoApplicableVolumes;
    } else if (!anyError && report.applicable > 0 && report.flushed == report.applicable) {
        report.status = VolumeFlushStatus::AllSucceeded;
    } else if (report.flushed > 0) {
        report.status = VolumeFlushStatus::Partial;
    } else {
        report.status = VolumeFlushStatus::Failed;
    }
    return report;
}

bool FlushRegistryCache(SetSystemInformation setInfo) {
    return setInfo && setInfo(kSystemRegistryReconciliationInformation, nullptr, 0) >= 0;
}

bool CombineMemoryLists(SetSystemInformation setInfo) {
    if (!setInfo) return false;
    MemoryCombineInformationEx info{};
    return setInfo(kSystemCombinePhysicalMemoryInformation, &info, sizeof(info)) >= 0;
}

bool ReadAvailableMemoryBytes(ULONGLONG& outBytes) {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) return false;
    outBytes = status.ullAvailPhys;
    return true;
}

}  // namespace

bool EnableCleanupPrivileges() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &token)) return false;
    const bool profile = EnablePrivilege(token, L"SeProfileSingleProcessPrivilege");
    const bool quota = EnablePrivilege(token, L"SeIncreaseQuotaPrivilege");
    CloseHandle(token);
    return profile && quota;
}
ExecutionResult Execute(DWORD mask) {
    ExecutionResult result{};
    mask &= kAllMask;
    result.requestedMask = mask;
    if (!mask) return result;

    auto setInfo = reinterpret_cast<SetSystemInformation>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetSystemInformation"));

    const bool hasBefore = ReadAvailableMemoryBytes(result.availableBeforeBytes);

    auto runStep = [&](DWORD flag, bool ok) {
        ++result.totalSteps;
        if (ok) {
            ++result.succeededSteps;
            result.succeededMask |= flag;
        }
    };

    // Order matches Mem Reduct 3.5.2. None of these calls terminate or suspend any process.
    if (mask & kWorkingSet)
        runStep(kWorkingSet, RunMemoryListAction(setInfo, MemoryListAction::TrimWorkingSets));
    if (mask & kSystemFileCache)
        runStep(kSystemFileCache, FlushSystemFileCache(setInfo));
    if (mask & kModifiedList)
        runStep(kModifiedList, RunMemoryListAction(setInfo, MemoryListAction::FlushModifiedList));
    if (mask & kStandbyList)
        runStep(kStandbyList, RunMemoryListAction(setInfo, MemoryListAction::PurgeStandbyList));
    if (mask & kStandbyPriority0)
        runStep(kStandbyPriority0, RunMemoryListAction(setInfo, MemoryListAction::PurgePriorityZeroStandby));
    if (mask & kModifiedFileCache) {
        ++result.totalSteps;
        result.volumeReport = FlushVolumeCaches();
        if (result.volumeReport.status == VolumeFlushStatus::AllSucceeded) {
            ++result.succeededSteps;
            result.succeededMask |= kModifiedFileCache;
        } else if (result.volumeReport.status == VolumeFlushStatus::NoApplicableVolumes) {
            ++result.skippedSteps;
            result.skippedMask |= kModifiedFileCache;
        } else if (result.volumeReport.status == VolumeFlushStatus::Partial) {
            ++result.partialSteps;
        }
    }
    if (mask & kRegistryCache)
        runStep(kRegistryCache, FlushRegistryCache(setInfo));
    if (mask & kCombineMemoryLists)
        runStep(kCombineMemoryLists, CombineMemoryLists(setInfo));

    const bool hasAfter = ReadAvailableMemoryBytes(result.availableAfterBytes);
    result.memoryStatsValid = hasBefore && hasAfter;


    return result;
}

}  // namespace memory_cleanup
