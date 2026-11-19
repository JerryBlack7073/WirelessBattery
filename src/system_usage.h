#pragma once

#include <windows.h>
#include <pdh.h>
#include <memory>
#include <vector>

struct SystemUsage {
    int cpu = -1;  // -1 = no valid sample yet
    int gpu = -1;
    int systemTemperature = -1;  // ACPI thermal zone, in Celsius
    int gpuTemperature = -1;
    int memory = -1;             // physical memory utilization, 0..100
    int pagefile = -1;           // pagefile / commit utilization, 0..100
    int memoryUsedMb = -1;       // used physical memory in MiB
    int memoryTotalMb = -1;      // total physical memory in MiB
};

class SystemUsageSampler {
public:
    SystemUsageSampler();
    ~SystemUsageSampler();

    SystemUsageSampler(const SystemUsageSampler&) = delete;
    SystemUsageSampler& operator=(const SystemUsageSampler&) = delete;

    SystemUsage Read();

private:
    class NvidiaTemperature;
    int ReadGpuUsage();
    int ReadSystemTemperature();

    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER cpu_ = nullptr;
    PDH_HCOUNTER gpu_ = nullptr;
    PDH_HCOUNTER thermalZone_ = nullptr;
    PDH_HCOUNTER pagefile_ = nullptr;
    std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> counterBuffer_;
    std::unique_ptr<NvidiaTemperature> nvidia_;
};
