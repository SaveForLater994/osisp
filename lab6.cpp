#define _WIN32_WINNT 0x0601
#define WINVER 0x0601

#include <windows.h>
#include <iostream>
#include <iomanip>
#include <string>
#include <vector>
#include <sstream>
#include <fstream>
#include <cstdint>
#include <numeric>
#include <algorithm>

// ============================================================================
// HARDCODED INDIVIDUALIZATION & SAFETY CONSTANTS (Variant 14, Student ID 062)
// ============================================================================
constexpr int VARIANT_ID = 14;
constexpr int STUDENT_ID = 62;
constexpr uint32_t SEED = 1000u + STUDENT_ID * 97u; // 7014
constexpr SIZE_T MIN_SAFE_ALLOC_MB = 16;
constexpr SIZE_T MAX_SAFE_ALLOC_MB = 128; // Safe upper limit per specification (32-128 MB)

struct MemorySnapshot {
    int index = 0;
    double timestampMs = 0.0;
    double apiCallMs = 0.0;
    DWORD memoryLoadPct = 0;
    DWORDLONG totalPhysBytes = 0;
    DWORDLONG availPhysBytes = 0;
    DWORDLONG usedPhysBytes = 0;
    DWORDLONG totalPageFileBytes = 0;
    DWORDLONG availPageFileBytes = 0;
    DWORDLONG totalVirtualBytes = 0;
    DWORDLONG availVirtualBytes = 0;
    DWORDLONG availExtendedVirtualBytes = 0;
};

struct Config {
    std::string role = "monitor";       // "monitor", "worker", or "bench"
    std::string runId = "062_RUN1";
    int samples = 12;                   // Number of periodic samples per run
    DWORD intervalMs = 500;             // Update interval: 100, 500, or 1000 ms
    SIZE_T allocMb = 64;                // Test workload allocation size (32-128 MB)
    bool spawnWorker = true;            // Automatically spawn test workload process
    bool quiet = false;
    std::string csvFile = "";
    std::string logFile = "";
};

// ============================================================================
// LOGGING & ERROR DIAGNOSTICS
// ============================================================================
std::string GetWallTimestamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::ostringstream oss;
    oss << std::setfill('0') << std::setw(2) << st.wHour << ":"
        << std::setfill('0') << std::setw(2) << st.wMinute << ":"
        << std::setfill('0') << std::setw(2) << st.wSecond << "."
        << std::setfill('0') << std::setw(3) << st.wMilliseconds;
    return oss.str();
}

void WriteLog(std::ofstream& logStream, bool quiet, const std::string& op, const std::string& obj, const std::string& status, DWORD errCode = 0) {
    std::ostringstream oss;
    oss << "[" << GetWallTimestamp() << "] " << op << " obj=" << obj << " status=" << status;
    if (errCode != 0) {
        oss << " err=" << errCode;
    }
    oss << "\n";
    std::string line = oss.str();
    if (!quiet) {
        std::cout << line;
        std::cout.flush();
    }
    if (logStream.is_open()) {
        logStream << line;
        logStream.flush();
    }
}

void PrintWinApiError(const std::string& funcName, const std::string& operation, std::ofstream& logStream) {
    DWORD errCode = GetLastError();
    LPSTR msgBuf = nullptr;
    FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, errCode, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), (LPSTR)&msgBuf, 0, NULL);

    std::string desc = msgBuf ? msgBuf : "Unknown system error";
    while (!desc.empty() && (desc.back() == '\n' || desc.back() == '\r')) desc.pop_back();
    if (msgBuf) LocalFree(msgBuf);

    std::cerr << "[" << GetWallTimestamp() << "] [ERROR] Function=" << funcName
              << " | Operation=" << operation
              << " | Code=" << errCode
              << " | Description=" << desc << "\n";
    WriteLog(logStream, true, funcName, operation, "FAIL", errCode);
}

double BytesToMiB(DWORDLONG bytes) {
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
}

double BytesToGiB(DWORDLONG bytes) {
    return static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
}

// ============================================================================
// CORE MEMORY MONITORING FUNCTION (GlobalMemoryStatusEx)
// ============================================================================
bool CaptureMemorySnapshot(int idx, LARGE_INTEGER qpcFreq, LARGE_INTEGER qpcStart, MemorySnapshot& outSnap, std::ofstream& logStream) {
    MEMORYSTATUSEX memStatus{};
    memStatus.dwLength = sizeof(MEMORYSTATUSEX); // Mandatory initialization before calling GlobalMemoryStatusEx

    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    BOOL ok = GlobalMemoryStatusEx(&memStatus);
    QueryPerformanceCounter(&t1);

    if (!ok) {
        PrintWinApiError("GlobalMemoryStatusEx", "Query physical and virtual memory status", logStream);
        return false;
    }

    outSnap.index = idx;
    outSnap.timestampMs = static_cast<double>(t0.QuadPart - qpcStart.QuadPart) * 1000.0 / qpcFreq.QuadPart;
    outSnap.apiCallMs = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / qpcFreq.QuadPart;
    outSnap.memoryLoadPct = memStatus.dwMemoryLoad;
    outSnap.totalPhysBytes = memStatus.ullTotalPhys;
    outSnap.availPhysBytes = memStatus.ullAvailPhys;
    outSnap.usedPhysBytes = memStatus.ullTotalPhys - memStatus.ullAvailPhys;
    outSnap.totalPageFileBytes = memStatus.ullTotalPageFile;
    outSnap.availPageFileBytes = memStatus.ullAvailPageFile;
    outSnap.totalVirtualBytes = memStatus.ullTotalVirtual;
    outSnap.availVirtualBytes = memStatus.ullAvailVirtual;
    outSnap.availExtendedVirtualBytes = memStatus.ullAvailExtendedVirtual;

    return true;
}

// ============================================================================
// SEPARATE TEST WORKLOAD PROCESS (--role worker)
// Safely allocates, touches (commits), holds, and frees bounded memory (32-128 MB)
// ============================================================================
int RunWorkerWorkload(const Config& cfg) {
    std::ofstream dummyLog;
    if (cfg.allocMb < MIN_SAFE_ALLOC_MB || cfg.allocMb > MAX_SAFE_ALLOC_MB) {
        std::cerr << "[WORKER ERROR] Safe allocation size must be between "
                  << MIN_SAFE_ALLOC_MB << " and " << MAX_SAFE_ALLOC_MB << " MB.\n";
        return 1;
    }

    DWORD pid = GetCurrentProcessId();
    if (!cfg.quiet) {
        std::cout << "[" << GetWallTimestamp() << "] WORKER_START PID=" << pid
                  << " STUDENT_ID=" << STUDENT_ID
                  << " allocMb=" << cfg.allocMb << " seed=" << SEED << "\n";
        std::cout.flush();
    }

    // Wait briefly so monitor captures baseline memory before allocation
    Sleep(cfg.intervalMs * 2);

    SIZE_T totalBytes = cfg.allocMb * 1024ULL * 1024ULL;
    const int chunks = 4;
    SIZE_T chunkBytes = totalBytes / chunks;
    std::vector<LPVOID> blocks(chunks, nullptr);

    uint32_t rng = SEED;

    for (int i = 0; i < chunks; ++i) {
        blocks[i] = VirtualAlloc(NULL, chunkBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (blocks[i] == NULL) {
            PrintWinApiError("VirtualAlloc", "Allocate test memory chunk", dummyLog);
            for (int j = 0; j < i; ++j) {
                if (blocks[j]) VirtualFree(blocks[j], 0, MEM_RELEASE);
            }
            return 1;
        }

        // Touch pages deterministically using hardcoded SEED so OS commits physical RAM frames
        volatile uint8_t* ptr = static_cast<volatile uint8_t*>(blocks[i]);
        for (SIZE_T offset = 0; offset < chunkBytes; offset += 4096) {
            rng = rng * 1664525u + 1013904223u;
            ptr[offset] = static_cast<uint8_t>(rng & 0xFF);
        }

        if (!cfg.quiet) {
            std::cout << "[" << GetWallTimestamp() << "] WORKER_ALLOC PID=" << pid
                      << " chunk=" << (i + 1) << "/" << chunks
                      << " committedMiB=" << ((i + 1) * (cfg.allocMb / chunks)) << "\n";
            std::cout.flush();
        }
        Sleep(cfg.intervalMs);
    }

    // Hold allocated memory for 2 intervals at peak consumption
    Sleep(cfg.intervalMs * 2);

    // Release all allocated memory cleanly
    for (int i = 0; i < chunks; ++i) {
        if (blocks[i] != nullptr) {
            if (!VirtualFree(blocks[i], 0, MEM_RELEASE)) {
                PrintWinApiError("VirtualFree", "Release test memory chunk", dummyLog);
            }
            blocks[i] = nullptr;
        }
    }

    if (!cfg.quiet) {
        std::cout << "[" << GetWallTimestamp() << "] WORKER_FREED PID=" << pid
                  << " releasedMiB=" << cfg.allocMb << "\n";
        std::cout.flush();
    }

    // Keep alive briefly so monitor records post-release recovery baseline
    Sleep(cfg.intervalMs * 2);
    return 0;
}

// ============================================================================
// MONITOR EXECUTION & INVARIANT VERIFICATION
// ============================================================================
struct RunSummary {
    DWORD intervalMs = 0;
    int runNumber = 1;
    double totalDurationMs = 0.0;
    double avgApiCallMs = 0.0;
    double avgActualPeriodMs = 0.0;
    DWORD minLoadPct = 100;
    DWORD maxLoadPct = 0;
    double minAvailPhysMiB = 0.0;
    double maxAvailPhysMiB = 0.0;
    double deltaPhysMiB = 0.0;
    double postFreeRecoveryMiB = 0.0;
    int samplesCaptured = 0;
    int errors = 0;
};

bool ExecuteMonitorSession(const Config& cfg, int runNum, std::ofstream& csvStream, std::ofstream& logStream, RunSummary& outSummary) {
    LARGE_INTEGER qpcFreq, qpcStart, qpcEnd;
    QueryPerformanceFrequency(&qpcFreq);

    PROCESS_INFORMATION workerPi{};
    bool workerSpawned = false;

    if (cfg.spawnWorker) {
        char exePath[MAX_PATH];
        GetModuleFileNameA(NULL, exePath, MAX_PATH);

        std::ostringstream cmd;
        cmd << "\"" << exePath << "\" --role worker"
            << " --alloc-mb " << cfg.allocMb
            << " --interval-ms " << cfg.intervalMs
            << (cfg.quiet ? " --quiet" : "");

        std::string cmdStr = cmd.str();
        std::vector<char> cmdBuf(cmdStr.begin(), cmdStr.end());
        cmdBuf.push_back('\0');

        STARTUPINFOA si{};
        si.cb = sizeof(si);
        if (CreateProcessA(NULL, cmdBuf.data(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &workerPi)) {
            workerSpawned = true;
            WriteLog(logStream, cfg.quiet, "PROC_SPAWN", "worker_pid=" + std::to_string(workerPi.dwProcessId), "OK");
        } else {
            PrintWinApiError("CreateProcessA", "Spawn memory test worker process", logStream);
            return false;
        }
    }

    std::vector<MemorySnapshot> snaps;
    snaps.reserve(cfg.samples);

    QueryPerformanceCounter(&qpcStart);

    if (!cfg.quiet) {
        std::cout << "\n====================================================================================================\n"
                  << "MEMORY MONITOR | VARIANT=" << VARIANT_ID << " | STUDENT_ID=" << STUDENT_ID
                  << " | SEED=" << SEED << " | RUN_ID=" << cfg.runId
                  << " | INTERVAL=" << cfg.intervalMs << " ms | WORKER_ALLOC=" << cfg.allocMb << " MB\n"
                  << "====================================================================================================\n"
                  << std::left << std::setw(5) << "#"
                  << std::setw(11) << "Time(ms)"
                  << std::setw(10) << "API(ms)"
                  << std::setw(8) << "Load%"
                  << std::setw(14) << "TotalPhys(GB)"
                  << std::setw(14) << "AvailPhys(MB)"
                  << std::setw(14) << "UsedPhys(MB)"
                  << std::setw(14) << "PageAvail(MB)"
                  << std::setw(14) << "VirtAvail(GB)" << "\n"
                  << "----------------------------------------------------------------------------------------------------\n";
    }

    for (int i = 1; i <= cfg.samples; ++i) {
        MemorySnapshot s;
        if (!CaptureMemorySnapshot(i, qpcFreq, qpcStart, s, logStream)) {
            outSummary.errors++;
            break;
        }
        snaps.push_back(s);

        if (!cfg.quiet) {
            std::cout << std::left << std::setw(5) << s.index
                      << std::setw(11) << std::fixed << std::setprecision(2) << s.timestampMs
                      << std::setw(10) << std::setprecision(4) << s.apiCallMs
                      << std::setw(8) << (std::to_string(s.memoryLoadPct) + "%")
                      << std::setw(14) << std::setprecision(2) << BytesToGiB(s.totalPhysBytes)
                      << std::setw(14) << std::setprecision(1) << BytesToMiB(s.availPhysBytes)
                      << std::setw(14) << std::setprecision(1) << BytesToMiB(s.usedPhysBytes)
                      << std::setw(14) << std::setprecision(1) << BytesToMiB(s.availPageFileBytes)
                      << std::setw(14) << std::setprecision(2) << BytesToGiB(s.availVirtualBytes) << "\n";
            std::cout.flush();
        }

        if (csvStream.is_open()) {
            csvStream << STUDENT_ID << "," << cfg.intervalMs << "," << runNum << "," << s.index << ","
                      << std::fixed << std::setprecision(3) << s.timestampMs << ","
                      << std::setprecision(5) << s.apiCallMs << ","
                      << s.memoryLoadPct << ","
                      << s.totalPhysBytes << "," << s.availPhysBytes << "," << s.usedPhysBytes << ","
                      << s.totalPageFileBytes << "," << s.availPageFileBytes << ","
                      << s.totalVirtualBytes << "," << s.availVirtualBytes << "\n";
        }

        if (i < cfg.samples) {
            Sleep(cfg.intervalMs);
        }
    }

    QueryPerformanceCounter(&qpcEnd);

    if (workerSpawned) {
        WaitForSingleObject(workerPi.hProcess, 10000);
        DWORD exitCode = 0;
        GetExitCodeProcess(workerPi.hProcess, &exitCode);
        WriteLog(logStream, cfg.quiet, "PROC_EXIT", "worker_exit=" + std::to_string(exitCode), (exitCode == 0 ? "OK" : "FAIL"));
        CloseHandle(workerPi.hThread);
        CloseHandle(workerPi.hProcess);
    }

    if (snaps.empty()) return false;

    outSummary.intervalMs = cfg.intervalMs;
    outSummary.runNumber = runNum;
    outSummary.totalDurationMs = static_cast<double>(qpcEnd.QuadPart - qpcStart.QuadPart) * 1000.0 / qpcFreq.QuadPart;
    outSummary.samplesCaptured = static_cast<int>(snaps.size());

    double sumApi = 0.0;
    double minAvail = BytesToMiB(snaps[0].availPhysBytes);
    double maxAvail = minAvail;
    DWORD minLoad = snaps[0].memoryLoadPct;
    DWORD maxLoad = minLoad;

    for (const auto& s : snaps) {
        sumApi += s.apiCallMs;
        double av = BytesToMiB(s.availPhysBytes);
        if (av < minAvail) minAvail = av;
        if (av > maxAvail) maxAvail = av;
        if (s.memoryLoadPct < minLoad) minLoad = s.memoryLoadPct;
        if (s.memoryLoadPct > maxLoad) maxLoad = s.memoryLoadPct;
    }

    outSummary.avgApiCallMs = sumApi / snaps.size();
    outSummary.avgActualPeriodMs = (snaps.size() > 1)
        ? ((snaps.back().timestampMs - snaps.front().timestampMs) / (snaps.size() - 1))
        : 0.0;
    outSummary.minLoadPct = minLoad;
    outSummary.maxLoadPct = maxLoad;
    outSummary.minAvailPhysMiB = minAvail;
    outSummary.maxAvailPhysMiB = maxAvail;
    outSummary.deltaPhysMiB = maxAvail - minAvail;
    outSummary.postFreeRecoveryMiB = BytesToMiB(snaps.back().availPhysBytes) - minAvail;

    return true;
}

int main(int argc, char* argv[]) {
    Config cfg;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--role" && i + 1 < argc) cfg.role = argv[++i];
        else if (arg == "--run-id" && i + 1 < argc) cfg.runId = argv[++i];
        else if (arg == "--samples" && i + 1 < argc) cfg.samples = std::stoi(argv[++i]);
        else if (arg == "--interval-ms" && i + 1 < argc) cfg.intervalMs = static_cast<DWORD>(std::stoul(argv[++i]));
        else if (arg == "--alloc-mb" && i + 1 < argc) cfg.allocMb = static_cast<SIZE_T>(std::stoull(argv[++i]));
        else if (arg == "--no-worker") cfg.spawnWorker = false;
        else if (arg == "--quiet") cfg.quiet = true;
        else if (arg == "--csv" && i + 1 < argc) cfg.csvFile = argv[++i];
        else if (arg == "--log" && i + 1 < argc) cfg.logFile = argv[++i];
    }

    if (cfg.role == "worker") {
        return RunWorkerWorkload(cfg);
    }

    if (cfg.allocMb < MIN_SAFE_ALLOC_MB || cfg.allocMb > MAX_SAFE_ALLOC_MB) {
        std::cerr << "[PARAM ERROR] --alloc-mb must be in range [" << MIN_SAFE_ALLOC_MB << ".." << MAX_SAFE_ALLOC_MB << "]\n";
        return 1;
    }

    std::ofstream logStream;
    if (!cfg.logFile.empty()) {
        logStream.open(cfg.logFile);
    }

    std::ofstream csvStream;
    if (!cfg.csvFile.empty()) {
        csvStream.open(cfg.csvFile);
        if (csvStream.is_open()) {
            csvStream << "StudentId,IntervalMs,Run,SampleIdx,TimestampMs,ApiCallMs,MemoryLoadPct,"
                      << "TotalPhysBytes,AvailPhysBytes,UsedPhysBytes,"
                      << "TotalPageFileBytes,AvailPageFileBytes,TotalVirtualBytes,AvailVirtualBytes\n";
        }
    }

    WriteLog(logStream, cfg.quiet, "MONITOR_START", "studentId=" + std::to_string(STUDENT_ID) + " seed=" + std::to_string(SEED) + " runId=" + cfg.runId, "OK");

    if (cfg.role == "bench") {
        // Variant 14 requirement: intervals 100, 500, and 1000 ms, 3 runs per interval
        std::vector<DWORD> intervals = { 100, 500, 1000 };
        std::cout << "=====================================================================================\n"
                  << "MEMORY MONITOR BENCHMARK | VARIANT=" << VARIANT_ID << " | STUDENT_ID=" << STUDENT_ID
                  << " | SEED=" << SEED << " | ALLOC=" << cfg.allocMb << " MB | SAMPLES/RUN=" << cfg.samples << "\n"
                  << "=====================================================================================\n";

        for (DWORD iv : intervals) {
            std::vector<double> durations, apiTimes, periods, deltas, recoveries;
            int totalErrors = 0;

            for (int run = 1; run <= 3; ++run) {
                Config runCfg = cfg;
                runCfg.intervalMs = iv;
                runCfg.quiet = true;

                RunSummary s;
                if (!ExecuteMonitorSession(runCfg, run, csvStream, logStream, s)) {
                    std::cerr << "[BENCH ERROR] Failed run " << run << " for interval=" << iv << " ms\n";
                    return 1;
                }
                durations.push_back(s.totalDurationMs);
                apiTimes.push_back(s.avgApiCallMs);
                periods.push_back(s.avgActualPeriodMs);
                deltas.push_back(s.deltaPhysMiB);
                recoveries.push_back(s.postFreeRecoveryMiB);
                totalErrors += s.errors;
            }

            double avgDur = std::accumulate(durations.begin(), durations.end(), 0.0) / 3.0;
            double avgApi = std::accumulate(apiTimes.begin(), apiTimes.end(), 0.0) / 3.0;
            double avgPer = std::accumulate(periods.begin(), periods.end(), 0.0) / 3.0;
            double avgDel = std::accumulate(deltas.begin(), deltas.end(), 0.0) / 3.0;
            double avgRec = std::accumulate(recoveries.begin(), recoveries.end(), 0.0) / 3.0;

            std::cout << "Interval=" << std::setw(4) << iv << " ms"
                      << " | Run1=" << std::setw(7) << std::fixed << std::setprecision(1) << durations[0]
                      << " Run2=" << std::setw(7) << durations[1]
                      << " Run3=" << std::setw(7) << durations[2]
                      << " | AvgDur=" << std::setw(7) << avgDur << " ms"
                      << " | ActualStep=" << std::setprecision(2) << avgPer << " ms"
                      << " | API=" << std::setprecision(4) << avgApi << " ms"
                      << " | DeltaRAM=" << std::setprecision(1) << avgDel << " MiB"
                      << " | FreedRAM=" << std::setprecision(1) << avgRec << " MiB"
                      << " | Err=" << totalErrors << "\n";
        }
    } else {
        RunSummary s;
        if (!ExecuteMonitorSession(cfg, 1, csvStream, logStream, s)) {
            return 1;
        }
        std::cout << "\n========================================================\n"
                  << "SESSION SUMMARY (STUDENT_ID=" << STUDENT_ID << ", Interval=" << s.intervalMs << " ms)\n"
                  << "========================================================\n"
                  << "Samples Captured       : " << s.samplesCaptured << " (Errors=" << s.errors << ")\n"
                  << "Total Session Time     : " << std::fixed << std::setprecision(2) << s.totalDurationMs << " ms\n"
                  << "Avg GlobalMemoryStatus : " << std::setprecision(4) << s.avgApiCallMs << " ms\n"
                  << "Avg Actual Step        : " << std::setprecision(2) << s.avgActualPeriodMs << " ms\n"
                  << "Memory Load Range      : " << s.minLoadPct << "% .. " << s.maxLoadPct << "%\n"
                  << "Avail Phys RAM Range   : " << std::setprecision(1) << s.minAvailPhysMiB << " .. " << s.maxAvailPhysMiB << " MiB\n"
                  << "Max Phys RAM Delta     : " << std::setprecision(1) << s.deltaPhysMiB << " MiB\n"
                  << "Post-Free RAM Recovery : " << std::setprecision(1) << s.postFreeRecoveryMiB << " MiB\n"
                  << "========================================================\n";
    }

    WriteLog(logStream, cfg.quiet, "MONITOR_STOP", "runId=" + cfg.runId, "OK");
    if (csvStream.is_open()) csvStream.close();
    if (logStream.is_open()) logStream.close();
    return 0;
}