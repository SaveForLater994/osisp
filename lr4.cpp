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
#include <algorithm>
#include <numeric>

struct SharedData {
    int A;
    int B;
    int C;
    int version;
};

enum class SyncMode {
    MUTEX,
    SRW,
    NONE // Optional mode to demonstrate race conditions when unsynchronized
};

enum class ParticipantRole {
    WRITER,
    READER
};

struct Config {
    SyncMode mode = SyncMode::SRW;
    int writers = 2;
    int readers = 4;
    int studentId = 62;       // Default STUDENT_ID = 062 (overridable via CLI)
    int baseOps = 200;        // Standard configuration: 200 operations per participant
    int operations = 0;       // Computed via formula unless explicitly overridden
    uint32_t seed = 0;        // Computed via formula unless explicitly overridden
    bool useFormula = true;
    int writeWorkMs = 2;      // Simulated write duration (ms)
    int readWorkMs = 1;       // Simulated read duration (ms)
    int intervalMs = 1;       // Delay between operations (ms)
    DWORD waitTimeoutMs = 5000;
    DWORD maxDurationMs = 60000;
    bool quiet = false;
    bool runBench = false;
    std::string csvFile = "result.csv";
};

struct ThreadStats {
    int id = 0;
    ParticipantRole role = ParticipantRole::READER;
    DWORD tid = 0;
    uint64_t completedOps = 0;
    uint64_t timeouts = 0;
    uint64_t invariantViolations = 0;
    uint64_t staleReads = 0;
    double totalWaitMs = 0.0;
    double maxWaitMs = 0.0;
};

struct GlobalContext {
    Config cfg;
    SharedData data{ 1, 2, 3, 1 };

    // Synchronization primitives
    HANDLE hMutex = NULL;
    SRWLOCK srwLock = SRWLOCK_INIT;
    CRITICAL_SECTION logCs;
    bool logCsInitialized = false;

    // Control flags & timing
    volatile LONG stopFlag = 0;
    LARGE_INTEGER qpcFreq{};
    LARGE_INTEGER startQpc{};

    std::vector<ThreadStats> stats;
};

// ============================================================================
// TIMING & THREAD-SAFE LOGGING
// ============================================================================
double GetElapsedMs(const GlobalContext* ctx) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart - ctx->startQpc.QuadPart) * 1000.0 / ctx->qpcFreq.QuadPart;
}

std::string SyncModeToString(SyncMode m) {
    switch (m) {
        case SyncMode::MUTEX: return "mutex";
        case SyncMode::SRW:   return "srw";
        case SyncMode::NONE:  return "none";
    }
    return "unknown";
}

void LogEvent(GlobalContext* ctx, const char* rolePrefix, int id, DWORD tid, const char* state, int version = -1, const char* extra = "") {
    if (ctx->cfg.quiet) return;

    double ms = GetElapsedMs(ctx);
    std::ostringstream oss;
    oss << "[" << std::setw(8) << std::fixed << std::setprecision(2) << ms << " ms] "
        << rolePrefix << id << " | TID=" << std::setw(5) << tid
        << " | STATE=" << std::left << std::setw(10) << state;
    if (version >= 0) {
        oss << " | VER=" << version;
    }
    if (extra && extra[0] != '\0') {
        oss << " | " << extra;
    }
    oss << "\n";

    EnterCriticalSection(&ctx->logCs);
    std::cout << oss.str();
    LeaveCriticalSection(&ctx->logCs);
}

void PrintWinApiError(const std::string& operation) {
    DWORD err = GetLastError();
    LPSTR msgBuf = nullptr;
    FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, err, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), (LPSTR)&msgBuf, 0, NULL);

    std::cerr << "[WINAPI ERROR] Operation: " << operation
              << " | GetLastError()=" << err
              << " | Description: " << (msgBuf ? msgBuf : "Unknown error\n");
    if (msgBuf) LocalFree(msgBuf);
}

// ============================================================================
// SYNCHRONIZATION WRAPPERS
// ============================================================================
bool AcquireWriteLock(GlobalContext* ctx, double& waitMsOut) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);

    if (ctx->cfg.mode == SyncMode::MUTEX) {
        DWORD res = WaitForSingleObject(ctx->hMutex, ctx->cfg.waitTimeoutMs);
        QueryPerformanceCounter(&t1);
        waitMsOut = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / ctx->qpcFreq.QuadPart;
        if (res == WAIT_OBJECT_0 || res == WAIT_ABANDONED) {
            return true;
        }
        return false; // WAIT_TIMEOUT or WAIT_FAILED
    } else if (ctx->cfg.mode == SyncMode::SRW) {
        AcquireSRWLockExclusive(&ctx->srwLock);
        QueryPerformanceCounter(&t1);
        waitMsOut = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / ctx->qpcFreq.QuadPart;
        return true;
    } else {
        waitMsOut = 0.0;
        return true;
    }
}

void ReleaseWriteLock(GlobalContext* ctx) {
    if (ctx->cfg.mode == SyncMode::MUTEX) {
        if (!ReleaseMutex(ctx->hMutex)) {
            PrintWinApiError("ReleaseMutex (Writer)");
        }
    } else if (ctx->cfg.mode == SyncMode::SRW) {
        ReleaseSRWLockExclusive(&ctx->srwLock);
    }
}

bool AcquireReadLock(GlobalContext* ctx, double& waitMsOut) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);

    if (ctx->cfg.mode == SyncMode::MUTEX) {
        DWORD res = WaitForSingleObject(ctx->hMutex, ctx->cfg.waitTimeoutMs);
        QueryPerformanceCounter(&t1);
        waitMsOut = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / ctx->qpcFreq.QuadPart;
        if (res == WAIT_OBJECT_0 || res == WAIT_ABANDONED) {
            return true;
        }
        return false;
    } else if (ctx->cfg.mode == SyncMode::SRW) {
        AcquireSRWLockShared(&ctx->srwLock);
        QueryPerformanceCounter(&t1);
        waitMsOut = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / ctx->qpcFreq.QuadPart;
        return true;
    } else {
        waitMsOut = 0.0;
        return true;
    }
}

void ReleaseReadLock(GlobalContext* ctx) {
    if (ctx->cfg.mode == SyncMode::MUTEX) {
        if (!ReleaseMutex(ctx->hMutex)) {
            PrintWinApiError("ReleaseMutex (Reader)");
        }
    } else if (ctx->cfg.mode == SyncMode::SRW) {
        ReleaseSRWLockShared(&ctx->srwLock);
    }
}

// ============================================================================
// WORKER THREADS: WRITER & READER
// ============================================================================
struct ThreadParam {
    GlobalContext* ctx;
    int statsIndex;
};

// Simple deterministic PRNG per thread
uint32_t NextRand(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

DWORD WINAPI WriterThreadProc(LPVOID lpParam) {
    ThreadParam* tp = static_cast<ThreadParam*>(lpParam);
    GlobalContext* ctx = tp->ctx;
    ThreadStats& st = ctx->stats[tp->statsIndex];
    st.tid = GetCurrentThreadId();

    uint32_t rng = ctx->cfg.seed + static_cast<uint32_t>(st.id * 7919);

    for (int op = 1; op <= ctx->cfg.operations; ++op) {
        if (InterlockedCompareExchange(&ctx->stopFlag, 0, 0) != 0) break;
        if (GetElapsedMs(ctx) > ctx->cfg.maxDurationMs) {
            InterlockedExchange(&ctx->stopFlag, 1);
            LogEvent(ctx, "WRITER ", st.id, st.tid, "TIMEOUT_MAX");
            break;
        }

        // Simulate arrival / preparation delay outside critical section
        if (ctx->cfg.intervalMs > 0) {
            DWORD delay = NextRand(rng) % (static_cast<uint32_t>(ctx->cfg.intervalMs) * 2 + 1);
            if (delay > 0) Sleep(delay);
        }

        LogEvent(ctx, "WRITER ", st.id, st.tid, "WAITING");

        double waitMs = 0.0;
        if (!AcquireWriteLock(ctx, waitMs)) {
            st.timeouts++;
            LogEvent(ctx, "WRITER ", st.id, st.tid, "TIMEOUT");
            continue;
        }

        st.totalWaitMs += waitMs;
        if (waitMs > st.maxWaitMs) st.maxWaitMs = waitMs;

        // Critical Section: Modify interconnected fields A, B, C, version
        int nextA = static_cast<int>((NextRand(rng) % 10000) + 1);
        int nextVer = ctx->data.version + 1;

        ctx->data.A = nextA;
        if (ctx->cfg.writeWorkMs > 0) {
            // Simulate non-atomic multi-step update inside the lock
            Sleep(ctx->cfg.writeWorkMs);
        }
        ctx->data.B = 2 * nextA;
        ctx->data.C = 3 * nextA;
        ctx->data.version = nextVer;

        // Self-check invariant before releasing lock
        if (ctx->data.B != 2 * ctx->data.A || ctx->data.C != 3 * ctx->data.A) {
            st.invariantViolations++;
        }

        LogEvent(ctx, "WRITER ", st.id, st.tid, "WRITING", nextVer);
        ReleaseWriteLock(ctx);

        st.completedOps++;
        LogEvent(ctx, "WRITER ", st.id, st.tid, "RELEASED", nextVer);
    }

    LogEvent(ctx, "WRITER ", st.id, st.tid, "FINISHED");
    return 0;
}

DWORD WINAPI ReaderThreadProc(LPVOID lpParam) {
    ThreadParam* tp = static_cast<ThreadParam*>(lpParam);
    GlobalContext* ctx = tp->ctx;
    ThreadStats& st = ctx->stats[tp->statsIndex];
    st.tid = GetCurrentThreadId();

    uint32_t rng = ctx->cfg.seed + static_cast<uint32_t>((st.id + 100) * 6271);
    int lastObservedVersion = 0;

    for (int op = 1; op <= ctx->cfg.operations; ++op) {
        if (InterlockedCompareExchange(&ctx->stopFlag, 0, 0) != 0) break;
        if (GetElapsedMs(ctx) > ctx->cfg.maxDurationMs) {
            InterlockedExchange(&ctx->stopFlag, 1);
            LogEvent(ctx, "READER ", st.id, st.tid, "TIMEOUT_MAX");
            break;
        }

        if (ctx->cfg.intervalMs > 0) {
            DWORD delay = NextRand(rng) % (static_cast<uint32_t>(ctx->cfg.intervalMs) * 2 + 1);
            if (delay > 0) Sleep(delay);
        }

        LogEvent(ctx, "READER ", st.id, st.tid, "WAITING");

        double waitMs = 0.0;
        if (!AcquireReadLock(ctx, waitMs)) {
            st.timeouts++;
            LogEvent(ctx, "READER ", st.id, st.tid, "TIMEOUT");
            continue;
        }

        st.totalWaitMs += waitMs;
        if (waitMs > st.maxWaitMs) st.maxWaitMs = waitMs;

        // Shared Critical Section: Read consistent snapshot
        SharedData snap = ctx->data;
        if (ctx->cfg.readWorkMs > 0) {
            Sleep(ctx->cfg.readWorkMs);
        }
        // Re-verify fields didn't mutate mid-read
        SharedData snapAfter = ctx->data;

        ReleaseReadLock(ctx);

        // Invariant checks: B == 2*A, C == 3*A, monotonic version, no mid-read tear
        bool violated = false;
        if (snap.B != 2 * snap.A || snap.C != 3 * snap.A) {
            violated = true;
        }
        if (snap.A != snapAfter.A || snap.B != snapAfter.B || snap.C != snapAfter.C || snap.version != snapAfter.version) {
            violated = true;
        }
        if (snap.version < lastObservedVersion) {
            violated = true;
        }

        if (violated) {
            st.invariantViolations++;
            LogEvent(ctx, "READER ", st.id, st.tid, "VIOLATION", snap.version, "INCONSISTENT_READ");
        } else {
            if (snap.version == lastObservedVersion) {
                st.staleReads++;
            }
            lastObservedVersion = snap.version;
            LogEvent(ctx, "READER ", st.id, st.tid, "READING", snap.version);
        }

        st.completedOps++;
    }

    LogEvent(ctx, "READER ", st.id, st.tid, "FINISHED");
    return 0;
}

// ============================================================================
// SINGLE EXPERIMENT EXECUTION & VALIDATION
// ============================================================================
struct ExperimentResult {
    std::string configName;
    SyncMode mode;
    int writers;
    int readers;
    int operationsPerThread;
    uint32_t seed;
    double elapsedMs;
    double throughputOpsPerSec;
    uint64_t totalWriterOps;
    uint64_t totalReaderOps;
    uint64_t totalViolations;
    uint64_t totalTimeouts;
    double avgWriterWaitMs;
    double avgReaderWaitMs;
    int finalVersion;
    bool postCheckOk;
};

int RunSingleExperiment(const Config& baseCfg, const std::string& label, ExperimentResult& outRes) {
    GlobalContext ctx;
    ctx.cfg = baseCfg;
    QueryPerformanceFrequency(&ctx.qpcFreq);

    if (!InitializeCriticalSectionEx(&ctx.logCs, 4000, 0)) {
        PrintWinApiError("InitializeCriticalSectionEx");
        return 1;
    }
    ctx.logCsInitialized = true;

    if (ctx.cfg.mode == SyncMode::MUTEX) {
        ctx.hMutex = CreateMutexW(NULL, FALSE, NULL);
        if (ctx.hMutex == NULL) {
            PrintWinApiError("CreateMutexW");
            DeleteCriticalSection(&ctx.logCs);
            return 1;
        }
    } else if (ctx.cfg.mode == SyncMode::SRW) {
        InitializeSRWLock(&ctx.srwLock);
    }

    int totalThreads = ctx.cfg.writers + ctx.cfg.readers;
    ctx.stats.resize(totalThreads);
    std::vector<ThreadParam> params(totalThreads);
    std::vector<HANDLE> handles(totalThreads, NULL);

    QueryPerformanceCounter(&ctx.startQpc);

    // Create Writer threads
    for (int i = 0; i < ctx.cfg.writers; ++i) {
        ctx.stats[i].id = i + 1;
        ctx.stats[i].role = ParticipantRole::WRITER;
        params[i] = { &ctx, i };
        handles[i] = CreateThread(NULL, 0, WriterThreadProc, &params[i], 0, NULL);
        if (handles[i] == NULL) {
            PrintWinApiError("CreateThread (Writer)");
            InterlockedExchange(&ctx.stopFlag, 1);
            for (int j = 0; j < i; ++j) {
                WaitForSingleObject(handles[j], INFINITE);
                CloseHandle(handles[j]);
            }
            if (ctx.hMutex) CloseHandle(ctx.hMutex);
            DeleteCriticalSection(&ctx.logCs);
            return 1;
        }
    }

    // Create Reader threads
    for (int i = 0; i < ctx.cfg.readers; ++i) {
        int idx = ctx.cfg.writers + i;
        ctx.stats[idx].id = i + 1;
        ctx.stats[idx].role = ParticipantRole::READER;
        params[idx] = { &ctx, idx };
        handles[idx] = CreateThread(NULL, 0, ReaderThreadProc, &params[idx], 0, NULL);
        if (handles[idx] == NULL) {
            PrintWinApiError("CreateThread (Reader)");
            InterlockedExchange(&ctx.stopFlag, 1);
            for (int j = 0; j < idx; ++j) {
                WaitForSingleObject(handles[j], INFINITE);
                CloseHandle(handles[j]);
            }
            if (ctx.hMutex) CloseHandle(ctx.hMutex);
            DeleteCriticalSection(&ctx.logCs);
            return 1;
        }
    }

    // Wait for all threads to finish cleanly
    WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), TRUE, INFINITE);
    double totalElapsedMs = GetElapsedMs(&ctx);

    for (HANDLE h : handles) {
        if (h != NULL) CloseHandle(h);
    }
    if (ctx.hMutex != NULL) {
        CloseHandle(ctx.hMutex);
        ctx.hMutex = NULL;
    }
    DeleteCriticalSection(&ctx.logCs);

    // Aggregate statistics and verify post-conditions
    uint64_t wOps = 0, rOps = 0, violations = 0, timeouts = 0;
    double wWaitSum = 0.0, rWaitSum = 0.0;

    for (const auto& st : ctx.stats) {
        violations += st.invariantViolations;
        timeouts += st.timeouts;
        if (st.role == ParticipantRole::WRITER) {
            wOps += st.completedOps;
            wWaitSum += st.totalWaitMs;
        } else {
            rOps += st.completedOps;
            rWaitSum += st.totalWaitMs;
        }
    }

    int expectedVersion = 1 + static_cast<int>(wOps);
    bool finalInvariantOk = (ctx.data.B == 2 * ctx.data.A) &&
                            (ctx.data.C == 3 * ctx.data.A) &&
                            (ctx.data.version == expectedVersion);

    if (!finalInvariantOk) {
        violations++;
    }

    outRes.configName = label;
    outRes.mode = ctx.cfg.mode;
    outRes.writers = ctx.cfg.writers;
    outRes.readers = ctx.cfg.readers;
    outRes.operationsPerThread = ctx.cfg.operations;
    outRes.seed = ctx.cfg.seed;
    outRes.elapsedMs = totalElapsedMs;
    outRes.throughputOpsPerSec = (totalElapsedMs > 0.0) ? ((wOps + rOps) * 1000.0 / totalElapsedMs) : 0.0;
    outRes.totalWriterOps = wOps;
    outRes.totalReaderOps = rOps;
    outRes.totalViolations = violations;
    outRes.totalTimeouts = timeouts;
    outRes.avgWriterWaitMs = (wOps > 0) ? (wWaitSum / wOps) : 0.0;
    outRes.avgReaderWaitMs = (rOps > 0) ? (rWaitSum / rOps) : 0.0;
    outRes.finalVersion = ctx.data.version;
    outRes.postCheckOk = (violations == 0 && timeouts == 0 && finalInvariantOk);

    return (violations == 0) ? 0 : 1;
}

void PrintExperimentSummary(const ExperimentResult& r) {
    std::cout << "------------------------------------------------------------------\n"
              << "EXPERIMENT SUMMARY [" << r.configName << "]\n"
              << "------------------------------------------------------------------\n"
              << "Sync Mechanism       : " << SyncModeToString(r.mode) << "\n"
              << "Topology             : " << r.writers << " Writers, " << r.readers << " Readers\n"
              << "Ops per Participant  : " << r.operationsPerThread << " (Seed=" << r.seed << ")\n"
              << "Completed Operations : Writers=" << r.totalWriterOps << ", Readers=" << r.totalReaderOps << "\n"
              << "Final SharedData     : version=" << r.finalVersion << "\n"
              << "Elapsed Time         : " << std::fixed << std::setprecision(2) << r.elapsedMs << " ms\n"
              << "Throughput           : " << std::fixed << std::setprecision(1) << r.throughputOpsPerSec << " ops/sec\n"
              << "Avg Lock Wait Time   : Writer=" << std::setprecision(3) << r.avgWriterWaitMs
              << " ms | Reader=" << r.avgReaderWaitMs << " ms\n"
              << "Timeouts             : " << r.totalTimeouts << "\n"
              << "Invariant Violations : " << r.totalViolations << (r.totalViolations == 0 ? " [OK]" : " [FAILED]") << "\n"
              << "------------------------------------------------------------------\n\n";
}

// ============================================================================
// FULL BENCHMARK SUITE (Standard + Individualized, 3 runs per config)
// ============================================================================
int RunBenchmarkSuite(const Config& baseCfg) {
    struct SeriesSpec {
        std::string seriesName;
        int studentId;
        uint32_t seed;
        int ops;
    };

    // Series 1: Standard parameters (BASE_OPERATIONS = 200, SEED = 1000)
    // Series 2: Individualized parameters (STUDENT_ID = 062 -> SEED = 7014, OPS = 510)
    uint32_t indSeed = 1000u + static_cast<uint32_t>(baseCfg.studentId) * 97u;
    int indOps = baseCfg.baseOps + baseCfg.studentId * 5;

    std::vector<SeriesSpec> seriesList = {
        { "STANDARD",       0,                 1000u,   baseCfg.baseOps },
        { "INDIVIDUALIZED", baseCfg.studentId, indSeed, indOps }
    };

    struct ConfigSpec {
        std::string name;
        SyncMode mode;
        int writers;
        int readers;
    };

    std::vector<ConfigSpec> configs = {
        { "Mutex_2W_4R", SyncMode::MUTEX, 2, 4 },
        { "SRW_2W_4R",   SyncMode::SRW,   2, 4 },
        { "Mutex_4W_2R", SyncMode::MUTEX, 4, 2 },
        { "SRW_4W_2R",   SyncMode::SRW,   4, 2 }
    };

    std::ofstream csv;
    if (!baseCfg.csvFile.empty()) {
        csv.open(baseCfg.csvFile);
        if (csv.is_open()) {
            csv << "Series,Config,Mode,Writers,Readers,OpsPerThread,Run,ElapsedMs,ThroughputOpsSec,AvgWriterWaitMs,AvgReaderWaitMs,Violations\n";
        }
    }

    int overallExitCode = 0;

    for (const auto& s : seriesList) {
        std::cout << "==================================================================\n"
                  << "BENCHMARK SERIES: " << s.seriesName
                  << " | STUDENT_ID=" << s.studentId
                  << " | SEED=" << s.seed
                  << " | OPS=" << s.ops << "\n"
                  << "==================================================================\n";

        for (const auto& c : configs) {
            std::vector<double> runTimes;
            std::vector<double> wWaits;
            std::vector<double> rWaits;
            std::vector<double> throughputs;
            uint64_t sumViolations = 0;

            for (int run = 1; run <= 3; ++run) {
                Config runCfg = baseCfg;
                runCfg.mode = c.mode;
                runCfg.writers = c.writers;
                runCfg.readers = c.readers;
                runCfg.operations = s.ops;
                runCfg.seed = s.seed;
                runCfg.quiet = true; // Disable console logging during timing measurements

                ExperimentResult res;
                int rc = RunSingleExperiment(runCfg, c.name, res);
                if (rc != 0) overallExitCode = 1;

                runTimes.push_back(res.elapsedMs);
                wWaits.push_back(res.avgWriterWaitMs);
                rWaits.push_back(res.avgReaderWaitMs);
                throughputs.push_back(res.throughputOpsPerSec);
                sumViolations += res.totalViolations;

                if (csv.is_open()) {
                    csv << s.seriesName << "," << c.name << "," << SyncModeToString(c.mode) << ","
                        << c.writers << "," << c.readers << "," << s.ops << "," << run << ","
                        << std::fixed << std::setprecision(2) << res.elapsedMs << ","
                        << std::setprecision(1) << res.throughputOpsPerSec << ","
                        << std::setprecision(3) << res.avgWriterWaitMs << ","
                        << std::setprecision(3) << res.avgReaderWaitMs << ","
                        << res.totalViolations << "\n";
                }
            }

            double avgTime = std::accumulate(runTimes.begin(), runTimes.end(), 0.0) / 3.0;
            double avgWW = std::accumulate(wWaits.begin(), wWaits.end(), 0.0) / 3.0;
            double avgRW = std::accumulate(rWaits.begin(), rWaits.end(), 0.0) / 3.0;
            double avgThr = std::accumulate(throughputs.begin(), throughputs.end(), 0.0) / 3.0;

            std::cout << std::left << std::setw(14) << c.name
                      << " | Run1=" << std::setw(7) << std::fixed << std::setprecision(1) << runTimes[0]
                      << " Run2=" << std::setw(7) << runTimes[1]
                      << " Run3=" << std::setw(7) << runTimes[2]
                      << " | Avg=" << std::setw(7) << avgTime << " ms"
                      << " | Thr=" << std::setw(7) << std::setprecision(1) << avgThr << " op/s"
                      << " | W_Wait=" << std::setprecision(2) << avgWW << "ms"
                      << " R_Wait=" << avgRW << "ms"
                      << " | Viol=" << sumViolations << "\n";
        }
        std::cout << "\n";
    }

    if (csv.is_open()) {
        csv.close();
        std::cout << "Benchmark CSV data saved to: " << baseCfg.csvFile << "\n";
    }

    return overallExitCode;
}

// ============================================================================
// CLI ARGUMENT PARSING & ENTRY POINT
// ============================================================================
void PrintUsage() {
    std::cout << "Usage: lab4.exe [options]\n"
              << "Options:\n"
              << "  --mode <mutex|srw|none>   Synchronization mechanism (default: srw)\n"
              << "  --writers <N>             Number of writer threads (default: 2)\n"
              << "  --readers <N>             Number of reader threads (default: 4)\n"
              << "  --student-id <ID>         Student ID for formulas (default: 62)\n"
              << "  --ops <N>                 Override operations per participant\n"
              << "  --seed <N>                Override PRNG seed\n"
              << "  --write-ms <ms>           Simulated write duration in ms (default: 2)\n"
              << "  --read-ms <ms>            Simulated read duration in ms (default: 1)\n"
              << "  --interval-ms <ms>        Mean arrival interval in ms (default: 1)\n"
              << "  --wait-ms <ms>            Mutex wait timeout in ms (default: 5000)\n"
              << "  --max-ms <ms>             Maximum experiment duration in ms (default: 60000)\n"
              << "  --quiet                   Disable per-operation event logging\n"
              << "  --bench                   Run full 3x benchmark suite (Standard + Individualized)\n"
              << "  --csv <filename>          Export benchmark results to CSV file\n"
              << "  --help                    Show this help message\n";
}

int main(int argc, char* argv[]) {
    Config cfg;
    bool explicitOps = false;
    bool explicitSeed = false;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            PrintUsage();
            return 0;
        } else if (arg == "--mode" && i + 1 < argc) {
            std::string m = argv[++i];
            if (m == "mutex") cfg.mode = SyncMode::MUTEX;
            else if (m == "srw") cfg.mode = SyncMode::SRW;
            else if (m == "none") cfg.mode = SyncMode::NONE;
            else {
                std::cerr << "Invalid --mode value: " << m << "\n";
                return 3;
            }
        } else if (arg == "--writers" && i + 1 < argc) {
            cfg.writers = std::stoi(argv[++i]);
        } else if (arg == "--readers" && i + 1 < argc) {
            cfg.readers = std::stoi(argv[++i]);
        } else if (arg == "--student-id" && i + 1 < argc) {
            cfg.studentId = std::stoi(argv[++i]);
        } else if (arg == "--ops" && i + 1 < argc) {
            cfg.operations = std::stoi(argv[++i]);
            explicitOps = true;
        } else if (arg == "--seed" && i + 1 < argc) {
            cfg.seed = static_cast<uint32_t>(std::stoul(argv[++i]));
            explicitSeed = true;
        } else if (arg == "--write-ms" && i + 1 < argc) {
            cfg.writeWorkMs = std::stoi(argv[++i]);
        } else if (arg == "--read-ms" && i + 1 < argc) {
            cfg.readWorkMs = std::stoi(argv[++i]);
        } else if (arg == "--interval-ms" && i + 1 < argc) {
            cfg.intervalMs = std::stoi(argv[++i]);
        } else if (arg == "--wait-ms" && i + 1 < argc) {
            cfg.waitTimeoutMs = static_cast<DWORD>(std::stoul(argv[++i]));
        } else if (arg == "--max-ms" && i + 1 < argc) {
            cfg.maxDurationMs = static_cast<DWORD>(std::stoul(argv[++i]));
        } else if (arg == "--quiet") {
            cfg.quiet = true;
        } else if (arg == "--bench") {
            cfg.runBench = true;
        } else if (arg == "--csv" && i + 1 < argc) {
            cfg.csvFile = argv[++i];
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            return 3;
        }
    }
    cfg.csvFile = "results.csv";
    if (cfg.writers <= 0 || cfg.readers <= 0 || cfg.studentId < 0) {
        std::cerr << "Invalid parameters: writers and readers must be > 0.\n";
        return 3;
    }

    // Apply individualization formulas unless overridden
    if (!explicitSeed) {
        cfg.seed = 1000u + static_cast<uint32_t>(cfg.studentId) * 97u;
    }
    if (!explicitOps) {
        cfg.operations = cfg.baseOps + cfg.studentId * 5;
    }

    if (cfg.runBench) {
        return RunBenchmarkSuite(cfg);
    }

    ExperimentResult res;
    std::string label = SyncModeToString(cfg.mode) + "_" + std::to_string(cfg.writers) + "W_" + std::to_string(cfg.readers) + "R";
    int rc = RunSingleExperiment(cfg, label, res);
    PrintExperimentSummary(res);

    return rc;
}