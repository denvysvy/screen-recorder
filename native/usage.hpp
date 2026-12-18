#pragma once
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

// Bench only. Sample this PID on the already-existing control thread.
class Usage {
    PDH_HQUERY query{};
    PDH_HCOUNTER engines{};
    std::wstring prefix = L"pid_"+std::to_wstring(GetCurrentProcessId())+L"_";
    unsigned samples{};
    double busy{}, encode{}, processing{};
    uint64_t start_cpu{};
    std::chrono::steady_clock::time_point start;

    static uint64_t cpu() {
        FILETIME created{},exited{},kernel{},user{};
        if (!GetProcessTimes(GetCurrentProcess(),&created,&exited,&kernel,&user)) return 0;
        auto ticks = [](FILETIME t) { return (uint64_t(t.dwHighDateTime)<<32)+t.dwLowDateTime; };
        return ticks(kernel)+ticks(user);
    }
public:
    Usage() {
        if (PdhOpenQueryW(nullptr,0,&query)==ERROR_SUCCESS &&
            PdhAddEnglishCounterW(query,L"\\GPU Engine(*)\\Utilization Percentage",0,&engines)==ERROR_SUCCESS)
            PdhCollectQueryData(query);
    }
    Usage(const Usage&)=delete;
    ~Usage() { if (query) PdhCloseQuery(query); }

    void begin() {
        start_cpu = cpu();
        start = std::chrono::steady_clock::now();
    }

    void sample() {
        if (!engines || PdhCollectQueryData(query)!=ERROR_SUCCESS) return;
        DWORD bytes{}, count{};
        if (PdhGetFormattedCounterArrayW(engines,PDH_FMT_DOUBLE,&bytes,&count,nullptr)!=PDH_MORE_DATA)
            return;
        std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> data(bytes/sizeof(PDH_FMT_COUNTERVALUE_ITEM_W)+1);
        if (PdhGetFormattedCounterArrayW(engines,PDH_FMT_DOUBLE,&bytes,&count,data.data())!=ERROR_SUCCESS)
            return;
        double peak=-1, enc=0, proc=0;
        for (DWORD i=0;i<count;++i) {
            const auto& row=data[i];
            if (row.FmtValue.CStatus>PDH_CSTATUS_NEW_DATA || !row.szName) continue;
            std::wstring_view name(row.szName);
            if (!name.starts_with(prefix)) continue;
            double v=row.FmtValue.doubleValue;
            peak=std::max(peak,v);
            if (name.find(L"engtype_VideoEncode")!=name.npos) enc=std::max(enc,v);
            if (name.find(L"engtype_VideoProcessing")!=name.npos) proc=std::max(proc,v);
        }
        if (peak<0) return;
        ++samples;
        busy+=peak;
        encode+=enc;
        processing+=proc;
    }

    void print() const {
        auto end_cpu=cpu();
        double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
        auto cores=GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        PROCESS_MEMORY_COUNTERS_EX mem{};
        bool ok=GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof mem);
        std::cout << "cpu_percent=" << (start_cpu && end_cpu>=start_cpu && cores ?
                      (end_cpu-start_cpu)/1e5/elapsed/cores : -1)
                  << " peak_working_set_mib=" << (ok ? mem.PeakWorkingSetSize/1048576.0 : -1)
                  << " peak_commit_mib=" << (ok ? mem.PeakPagefileUsage/1048576.0 : -1)
                  << " gpu_samples=" << samples
                  << " gpu_busiest_engine_percent=" << (samples ? busy/samples : -1)
                  << " gpu_encode_percent=" << (samples ? encode/samples : -1)
                  << " gpu_video_processing_percent=" << (samples ? processing/samples : -1) << '\n';
    }
};
