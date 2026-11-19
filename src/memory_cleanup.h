#pragma once

#include <windows.h>

namespace memory_cleanup {

enum Mask : DWORD {
    kWorkingSet         = 0x01,  // Trim process working sets (no processes are terminated)
    kSystemFileCache    = 0x02,  // Flush system file cache working set
    kStandbyPriority0   = 0x04,  // Purge priority-0 standby list
    kStandbyList        = 0x08,  // Purge full standby list (off by default)
    kModifiedList       = 0x10,  // Flush modified page list (off by default)
    kCombineMemoryLists = 0x20,  // Combine identical physical memory pages (Win10+)
    kRegistryCache      = 0x40,  // Flush registry cache (Win8.1+)
    kModifiedFileCache  = 0x80,  // Flush modified volume file caches

    kDefaultMask = kWorkingSet | kSystemFileCache | kStandbyPriority0 |
                   kModifiedFileCache | kRegistryCache | kCombineMemoryLists,
    kAllMask     = kDefaultMask | kModifiedList | kStandbyList,
};

enum class VolumeFlushStatus {
    NotRequested,
    AllSucceeded,
    Partial,
    NoApplicableVolumes,
    Failed,
};

struct VolumeFlushReport {
    VolumeFlushStatus status = VolumeFlushStatus::NotRequested;
    int applicable = 0;
    int skipped = 0;
    int queryFailed = 0;
    int openFailed = 0;
    int flushFailed = 0;
    int flushed = 0;
    bool enumFailed = false;
    DWORD lastError = ERROR_SUCCESS;
};

struct ExecutionResult {
    DWORD requestedMask = 0;
    DWORD succeededMask = 0;
    DWORD skippedMask = 0;
    int totalSteps = 0;
    int succeededSteps = 0;
    int partialSteps = 0;
    int skippedSteps = 0;
    VolumeFlushReport volumeReport{};
    ULONGLONG availableBeforeBytes = 0;
    ULONGLONG availableAfterBytes = 0;
    bool memoryStatsValid = false;
};

bool EnableCleanupPrivileges();
ExecutionResult Execute(DWORD mask);

bool IsFullInstallation();
void Start(HWND owner, UINT completedMessage, DWORD mask);
void Finish(HWND owner);
void Close();

}  // namespace memory_cleanup
