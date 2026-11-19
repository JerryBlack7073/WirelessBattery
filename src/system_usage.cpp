#include "system_usage.h"

#include <pdhmsg.h>
#include <shlobj.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <string_view>

namespace {

bool IsValid(const PDH_FMT_COUNTERVALUE& value) {
    return (value.CStatus == PDH_CSTATUS_VALID_DATA || value.CStatus == PDH_CSTATUS_NEW_DATA) &&
           std::isfinite(value.doubleValue) && value.doubleValue >= 0;
}

int Percent(double value) {
    return static_cast<int>(std::lround(std::clamp(value, 0.0, 100.0)));
}

DWORD ReadCounterArray(PDH_HCOUNTER counter, std::vector<PDH_FMT_COUNTERVALUE_ITEM_W>& buffer) {
    constexpr DWORD format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100;
    constexpr size_t itemSize = sizeof(PDH_FMT_COUNTERVALUE_ITEM_W);
    DWORD bytes = static_cast<DWORD>(buffer.size() * itemSize);
    DWORD count = 0;
    PDH_STATUS status = PdhGetFormattedCounterArrayW(counter, format, &bytes, &count,
                                                    buffer.empty() ? nullptr : buffer.data());
    if (status == PDH_MORE_DATA && bytes) {
        buffer.resize((static_cast<size_t>(bytes) + itemSize - 1) / itemSize);
        bytes = static_cast<DWORD>(buffer.size() * itemSize);
        status = PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, buffer.data());
    }
    return status == ERROR_SUCCESS ? count : 0;
}

HMODULE LoadNvml() {
    HMODULE module = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module) return module;

    wchar_t programFiles[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, SHGFP_TYPE_CURRENT, programFiles)))
        return nullptr;
    std::wstring path = std::wstring(programFiles) + L"\\NVIDIA Corporation\\NVSMI\\nvml.dll";
    return LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
}

}  // namespace

class SystemUsageSampler::NvidiaTemperature {
public:
    NvidiaTemperature() {
        module_ = LoadNvml();
        if (!module_) return;

        auto init = reinterpret_cast<Action>(GetProcAddress(module_, "nvmlInit_v2"));
        shutdown_ = reinterpret_cast<Action>(GetProcAddress(module_, "nvmlShutdown"));
        count_ = reinterpret_cast<DeviceCount>(GetProcAddress(module_, "nvmlDeviceGetCount_v2"));
        device_ = reinterpret_cast<DeviceByIndex>(GetProcAddress(module_, "nvmlDeviceGetHandleByIndex_v2"));
        temperature_ = reinterpret_cast<ReadTemperature>(GetProcAddress(module_, "nvmlDeviceGetTemperature"));
        initialized_ = init && shutdown_ && count_ && device_ && temperature_ && init() == kSuccess;
    }

    ~NvidiaTemperature() {
        if (initialized_) shutdown_();
        if (module_) FreeLibrary(module_);
    }

    int Read() const {
        unsigned count = 0;
        if (!initialized_ || count_(&count) != kSuccess) return -1;
        int hottest = -1;
        for (unsigned i = 0; i < count; ++i) {
            Device* handle = nullptr;
            unsigned celsius = 0;
            if (device_(i, &handle) == kSuccess &&
                temperature_(handle, kGpuSensor, &celsius) == kSuccess && celsius <= 150) {
                hottest = std::max(hottest, static_cast<int>(celsius));
            }
        }
        return hottest;
    }

private:
    struct Device;
    static constexpr int kSuccess = 0;      // NVML_SUCCESS
    static constexpr unsigned kGpuSensor = 0;  // NVML_TEMPERATURE_GPU

    using Action = int (__cdecl*)();
    using DeviceCount = int (__cdecl*)(unsigned*);
    using DeviceByIndex = int (__cdecl*)(unsigned, Device**);
    using ReadTemperature = int (__cdecl*)(Device*, unsigned, unsigned*);

    HMODULE module_ = nullptr;
    Action shutdown_ = nullptr;
    DeviceCount count_ = nullptr;
    DeviceByIndex device_ = nullptr;
    ReadTemperature temperature_ = nullptr;
    bool initialized_ = false;
};

SystemUsageSampler::SystemUsageSampler() : nvidia_(std::make_unique<NvidiaTemperature>()) {
    if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) return;

    if (PdhAddEnglishCounterW(query_, L"\\Processor Information(_Total)\\% Processor Time", 0, &cpu_) != ERROR_SUCCESS)
        cpu_ = nullptr;
    if (PdhAddEnglishCounterW(query_, L"\\GPU Engine(*)\\Utilization Percentage", 0, &gpu_) != ERROR_SUCCESS)
        gpu_ = nullptr;
    if (PdhAddEnglishCounterW(query_, L"\\Thermal Zone Information(*)\\High Precision Temperature", 0, &thermalZone_) != ERROR_SUCCESS)
        thermalZone_ = nullptr;
    if (PdhAddEnglishCounterW(query_, L"\\Paging File(_Total)\\% Usage", 0, &pagefile_) != ERROR_SUCCESS)
        pagefile_ = nullptr;

    // Percentage counters need a baseline before they can report a rate.
    PdhCollectQueryData(query_);
}

SystemUsageSampler::~SystemUsageSampler() {
    if (query_) PdhCloseQuery(query_);
}

SystemUsage SystemUsageSampler::Read() {
    SystemUsage usage;
    MEMORYSTATUSEX mem{};
    mem.dwLength = sizeof(mem);
    if (GlobalMemoryStatusEx(&mem) && mem.ullTotalPhys > 0) {
        const ULONGLONG usedPhys = mem.ullTotalPhys >= mem.ullAvailPhys ? (mem.ullTotalPhys - mem.ullAvailPhys) : 0;
        usage.memory = Percent(static_cast<double>(usedPhys) * 100.0 / static_cast<double>(mem.ullTotalPhys));
        usage.memoryUsedMb = static_cast<int>(usedPhys / (1024ULL * 1024ULL));
        usage.memoryTotalMb = static_cast<int>(mem.ullTotalPhys / (1024ULL * 1024ULL));
    }
    usage.gpuTemperature = nvidia_->Read();
    if (!query_ || PdhCollectQueryData(query_) != ERROR_SUCCESS) return usage;

    PDH_FMT_COUNTERVALUE cpu{};
    if (cpu_ && PdhGetFormattedCounterValue(cpu_, PDH_FMT_DOUBLE, nullptr, &cpu) == ERROR_SUCCESS && IsValid(cpu))
        usage.cpu = Percent(cpu.doubleValue);
    if (gpu_) usage.gpu = ReadGpuUsage();
    if (thermalZone_) usage.systemTemperature = ReadSystemTemperature();
    PDH_FMT_COUNTERVALUE pf{};
    if (pagefile_ && PdhGetFormattedCounterValue(pagefile_, PDH_FMT_DOUBLE, nullptr, &pf) == ERROR_SUCCESS && IsValid(pf))
        usage.pagefile = Percent(pf.doubleValue);
    return usage;
}

int SystemUsageSampler::ReadSystemTemperature() {
    const DWORD count = ReadCounterArray(thermalZone_, counterBuffer_);
    int hottest = -1;
    for (DWORD i = 0; i < count; ++i) {
        const auto& value = counterBuffer_[i].FmtValue;
        if (!IsValid(value)) continue;
        double celsius = value.doubleValue / 10.0 - 273.15;
        if (celsius >= 0.0 && celsius <= 150.0)
            hottest = std::max(hottest, static_cast<int>(std::lround(celsius)));
    }
    return hottest;
}

int SystemUsageSampler::ReadGpuUsage() {
    const DWORD count = ReadCounterArray(gpu_, counterBuffer_);
    // Instances are per process. Sum by adapter and engine before finding the busiest engine.
    std::map<std::wstring_view, double> engines;
    double busiest = 0;
    for (DWORD i = 0; i < count; ++i) {
        const auto& item = counterBuffer_[i];
        if (!item.szName || !IsValid(item.FmtValue)) continue;
        std::wstring_view instance = item.szName;
        auto adapter = instance.find(L"_luid_");
        auto type = instance.find(L"_engtype_", adapter);
        if (adapter == std::wstring_view::npos || type == std::wstring_view::npos) continue;
        auto& total = engines[instance.substr(adapter, type - adapter)];
        total += item.FmtValue.doubleValue;
        busiest = std::max(busiest, total);
    }
    return engines.empty() ? -1 : Percent(busiest);
}
