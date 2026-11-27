#include "ui/SystemStats.h"
#include <algorithm>
#include <chrono>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <time.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#endif

#ifdef _WIN32
namespace {
uint64_t ticks(const FILETIME& f) { return (uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
}  // namespace
#else
namespace {
// "Key:   123 kB" lines of /proc/self/status and /proc/meminfo, in bytes (0 if missing).
void readKb(const char* file, std::initializer_list<std::pair<const char*, uint64_t*>> keys) {
    for (const auto& k : keys) *k.second = 0;
    FILE* f = std::fopen(file, "r");
    if (!f) return;
    char line[256];
    while (std::fgets(line, sizeof line, f))
        for (const auto& [name, out] : keys) {
            const size_t n = std::strlen(name);
            if (std::strncmp(line, name, n) == 0 && line[n] == ':')
                *out = uint64_t(std::strtoull(line + n + 1, nullptr, 10)) * 1024;
        }
    std::fclose(f);
}
uint64_t nanos(clockid_t c) {
    timespec t{};
    clock_gettime(c, &t);
    return uint64_t(t.tv_sec) * 1000000000ull + uint64_t(t.tv_nsec);
}
}  // namespace
#endif

void SystemStats::update() {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (lastSample_ >= 0 && now - lastSample_ < 1.0) return;
    lastSample_ = now;
    cores = std::max(1u, std::thread::hardware_concurrency());
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof pmc;
    // The K32 name is in kernel32 itself, so no psapi.lib.
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc)) {
        privateBytes = pmc.PrivateUsage;
        workingSet = pmc.WorkingSetSize;
        peakWorkingSet = pmc.PeakWorkingSetSize;
    }
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        ramTotal = ms.ullTotalPhys;
        ramUsed = ms.ullTotalPhys - ms.ullAvailPhys;
    }
    // CPU: the time used since the last sample, of the time all cores had.
    FILETIME create, exit, kernel, user, idle, sysKernel, sysUser, wall;
    GetSystemTimeAsFileTime(&wall);
    const bool proc = GetProcessTimes(GetCurrentProcess(), &create, &exit, &kernel, &user);
    const bool sys = GetSystemTimes(&idle, &sysKernel, &sysUser);
    const uint64_t procT = proc ? ticks(kernel) + ticks(user) : 0;
    if (lastWall_ && proc && ticks(wall) > lastWall_)
        cpu = std::clamp(float(double(procT - lastProc_) / (double(ticks(wall) - lastWall_) * cores)), 0.0f, 1.0f);
    if (sys) {
        // System kernel time includes the idle time.
        const uint64_t k = ticks(sysKernel), u = ticks(sysUser), i = ticks(idle);
        const uint64_t total = (k - lastKernel_) + (u - lastUser_);
        if (lastKernel_ && total > 0)
            systemCpu = std::clamp(1.0f - float(double(i - lastIdle_) / double(total)), 0.0f, 1.0f);
        lastKernel_ = k, lastUser_ = u, lastIdle_ = i;
    }
    lastProc_ = procT;
    lastWall_ = ticks(wall);
#else
    // Linux: Windows' private bytes are closest to the anonymous memory in RAM plus what's swapped.
    uint64_t anon = 0, swap = 0, total = 0, avail = 0;
    readKb("/proc/self/status", {{"VmRSS", &workingSet}, {"VmHWM", &peakWorkingSet}, {"RssAnon", &anon}, {"VmSwap", &swap}});
    privateBytes = anon + swap;
    readKb("/proc/meminfo", {{"MemTotal", &total}, {"MemAvailable", &avail}});
    ramTotal = total;
    ramUsed = total > avail ? total - avail : 0;
    // CPU in nanoseconds: the process's time used since the last sample, of the time all cores had.
    const uint64_t wall = nanos(CLOCK_MONOTONIC), procT = nanos(CLOCK_PROCESS_CPUTIME_ID);
    if (lastWall_ && wall > lastWall_)
        cpu = std::clamp(float(double(procT - lastProc_) / (double(wall - lastWall_) * cores)), 0.0f, 1.0f);
    lastProc_ = procT, lastWall_ = wall;
    // The system's: /proc/stat's first line, in clock ticks (idle and iowait count as idle).
    if (FILE* f = std::fopen("/proc/stat", "r")) {
        unsigned long long v[8] = {};
        if (std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
                        &v[6], &v[7]) >= 4) {
            uint64_t sum = 0;
            for (unsigned long long x : v) sum += x;
            const uint64_t idle = v[3] + v[4];
            if (lastKernel_ && sum > lastKernel_)
                systemCpu = std::clamp(1.0f - float(double(idle - lastIdle_) / double(sum - lastKernel_)), 0.0f, 1.0f);
            lastKernel_ = sum, lastIdle_ = idle;  // lastKernel_ holds the total here
        }
        std::fclose(f);
    }
#endif
}
