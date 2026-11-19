#pragma once

#include <array>
#include <cstdint>

#include "../memory_cleanup.h"

namespace memory_cleanup::protocol {

inline constexpr wchar_t kServiceName[] = L"WirelessBatteryCleanup";
inline constexpr wchar_t kPipeName[] = LR"(\\.\pipe\WirelessBatteryCleanup)";
inline constexpr std::uint32_t kVersion = 0x57424301;
inline constexpr DWORD kCooldownMs = 5000;

// IDs 1–8 are stable, in menu order, and independent of the stored settings mask.
inline constexpr std::array<DWORD, 8> kOptions{
    kWorkingSet, kSystemFileCache, kStandbyPriority0, kModifiedFileCache,
    kRegistryCache, kCombineMemoryLists, kModifiedList, kStandbyList,
};

struct Request {
    std::uint32_t version = kVersion;
    std::array<std::uint8_t, kOptions.size()> options{};
};

enum class Status : std::uint32_t { InvalidRequest, RateLimited, Complete, Partial, Failed };

struct Reply {
    std::uint64_t availableBeforeBytes = 0;
    std::uint64_t availableAfterBytes = 0;
    std::uint32_t version = kVersion;
    Status status = Status::InvalidRequest;
    std::uint32_t succeededMask = 0;
    std::uint32_t skippedMask = 0;
    std::uint32_t memoryStatsValid = 0;
    std::uint32_t volumeError = 0;
};

static_assert(sizeof(Request) == 12);
static_assert(sizeof(Reply) == 40);

inline Request MakeRequest(DWORD mask) {
    Request request;
    size_t count = 0;
    for (size_t i = 0; i < kOptions.size(); ++i) {
        if (mask & kOptions[i]) request.options[count++] = static_cast<std::uint8_t>(i + 1);
    }
    return request;
}

// Return zero for an empty request or any invalid, repeated, or trailing ID.
inline DWORD DecodeRequest(const Request& request) {
    if (request.version != kVersion) return 0;
    DWORD mask = 0;
    bool padding = false;
    for (auto id : request.options) {
        if (id == 0) {
            padding = true;
            continue;
        }
        if (padding || id > kOptions.size()) return 0;
        const DWORD flag = kOptions[id - 1];
        if (mask & flag) return 0;
        mask |= flag;
    }
    return mask;
}

}  // namespace memory_cleanup::protocol
