/*
 * Android performance controller: ADPF frame hints, big/prime-core affinity
 * and Adreno Turbo Mode. Adapted from the toolkit's reference Android port
 * (os/android/adpf.cpp and gpu_drivers.cpp) for this single native module.
 *
 * Everything here is best-effort: if a device lacks libandroid.so's APDF
 * symbols, /dev/kgsl-3d0, or big cores, the relevant part logs once and is
 * skipped. Override points in env.txt:
 *   DCP3_ADPF=0           no performance hint session
 *   DCP3_CPU_AFFINITY=0   leave threads on all cores
 *   DCP3_ADRENO_TURBO=1   hold the Adreno GPU at its highest clocks
 */
#ifdef __ANDROID__
#include "android_perf.h"

#include <dlfcn.h>
#include <sched.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <strings.h>

extern "C" void adrenotools_set_turbo(bool turbo);

struct APerformanceHintManager;
struct APerformanceHintSession;

namespace {

int64_t mono_ns()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

uint64_t mono_us()
{
    return (uint64_t)(mono_ns() / 1000LL);
}

bool env_off(const char* name)
{
    const char* e = getenv(name);
    return e && *e && (!strcmp(e, "0") || !strcasecmp(e, "off") ||
                       !strcasecmp(e, "false") || !strcasecmp(e, "no"));
}

bool env_on(const char* name)
{
    const char* e = getenv(name);
    return e && *e && (strcmp(e, "1") == 0 || !strcasecmp(e, "on") ||
                       !strcasecmp(e, "true") || !strcasecmp(e, "yes"));
}

/* ---- ADPF ---------------------------------------------------------------- */

constexpr int kMaxTids = 16;
constexpr int64_t kMinActualNs = 100000LL;
constexpr int64_t kMaxActualNs = 250000000LL;

struct AdpfApi {
    APerformanceHintManager* (*getManager)(void) = nullptr;
    APerformanceHintSession* (*createSession)(APerformanceHintManager*, const int32_t*, size_t,
                                              int64_t) = nullptr;
    int64_t (*getPreferredUpdateRateNanos)(APerformanceHintManager*) = nullptr;
    int (*updateTargetWorkDuration)(APerformanceHintSession*, int64_t) = nullptr;
    int (*reportActualWorkDuration)(APerformanceHintSession*, int64_t) = nullptr;
    void (*closeSession)(APerformanceHintSession*) = nullptr;
    int (*setThreads)(APerformanceHintSession*, const pid_t*, size_t) = nullptr;
};

std::mutex s_mu;
void* s_lib = nullptr;
AdpfApi s_api;
APerformanceHintManager* s_manager = nullptr;
APerformanceHintSession* s_session = nullptr;
bool s_init_attempted = false;
bool s_shutdown = false;
int32_t s_tids[kMaxTids];
int s_ntids = 0;
int64_t s_preferred_rate_ns = 0;
int64_t s_last_target_ns = 0;
int64_t s_last_report_ns = 0;
int64_t s_pending_max_actual_ns = 0;
std::atomic<int64_t> s_target_ns{16666667LL};
std::atomic<uint64_t> s_last_present_ns{0};

void close_stale_session_locked(const char* op, int rc)
{
    fprintf(stderr, "[adpf] %s failed (%d); closing stale session\n", op, rc);
    if (s_session && s_api.closeSession) s_api.closeSession(s_session);
    s_session = nullptr;
    s_last_target_ns = 0;
    s_last_report_ns = 0;
    s_pending_max_actual_ns = 0;
}

void prune_dead_tids_locked()
{
    const pid_t pid = getpid();
    int keep = 0;
    for (int i = 0; i < s_ntids; i++) {
        if (s_tids[i] > 0 && syscall(SYS_tgkill, pid, (pid_t)s_tids[i], 0) == 0)
            s_tids[keep++] = s_tids[i];
    }
    s_ntids = keep;
}

int set_threads_with_prune_locked()
{
    prune_dead_tids_locked();
    if (s_ntids <= 0 || !s_api.setThreads) return 0;
    pid_t pids[kMaxTids];
    for (int i = 0; i < s_ntids; i++) pids[i] = (pid_t)s_tids[i];
    int rc = s_api.setThreads(s_session, pids, (size_t)s_ntids);
    if (rc != 0) {
        prune_dead_tids_locked();
        if (s_ntids <= 0) return 0;
        for (int i = 0; i < s_ntids; i++) pids[i] = (pid_t)s_tids[i];
        rc = s_api.setThreads(s_session, pids, (size_t)s_ntids);
    }
    return rc;
}

void init_adpf_locked()
{
    s_init_attempted = true;
    if (env_off("DCP3_ADPF")) {
        fprintf(stderr, "[adpf] disabled by DCP3_ADPF\n");
        return;
    }
    s_lib = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (!s_lib) {
        fprintf(stderr, "[adpf] unavailable: %s\n", dlerror());
        return;
    }
#define LOAD(field, sym) field = reinterpret_cast<decltype(field)>(dlsym(s_lib, sym))
    LOAD(s_api.getManager, "APerformanceHint_getManager");
    LOAD(s_api.createSession, "APerformanceHint_createSession");
    LOAD(s_api.getPreferredUpdateRateNanos, "APerformanceHint_getPreferredUpdateRateNanos");
    LOAD(s_api.updateTargetWorkDuration, "APerformanceHint_updateTargetWorkDuration");
    LOAD(s_api.reportActualWorkDuration, "APerformanceHint_reportActualWorkDuration");
    LOAD(s_api.closeSession, "APerformanceHint_closeSession");
    LOAD(s_api.setThreads, "APerformanceHint_setThreads");
#undef LOAD
    if (!s_api.getManager || !s_api.createSession || !s_api.getPreferredUpdateRateNanos ||
        !s_api.updateTargetWorkDuration || !s_api.reportActualWorkDuration || !s_api.closeSession) {
        fprintf(stderr, "[adpf] unavailable: APerformanceHint symbols not present (requires Android 13+)\n");
        dlclose(s_lib);
        s_lib = nullptr;
        s_api = {};
        return;
    }
    s_manager = s_api.getManager();
    if (!s_manager) {
        fprintf(stderr, "[adpf] unavailable: no manager\n");
        dlclose(s_lib);
        s_lib = nullptr;
        s_api = {};
        return;
    }
    s_preferred_rate_ns = s_api.getPreferredUpdateRateNanos(s_manager);
}

/* ---- CPU affinity -------------------------------------------------------- */

std::once_flag s_probe_once;
cpu_set_t s_big_mask;
unsigned long long s_big_mask_bits = 0;
int s_big_count = 0;
bool s_has_big_mask = false;
cpu_set_t s_little_mask;
unsigned long long s_little_mask_bits = 0;
int s_little_count = 0;
bool s_has_little_mask = false;

void probe_big_cores()
{
    unsigned long khz[32] = {};
    int valid = 0;
    unsigned long min_khz = 0, max_khz = 0;
    for (int i = 0; i < 32; i++) {
        char path[96];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        FILE* f = fopen(path, "r");
        if (!f) continue;
        unsigned long v = 0;
        const int ok = fscanf(f, "%lu", &v);
        fclose(f);
        if (ok != 1 || v == 0) continue;
        khz[i] = v;
        if (valid == 0 || v < min_khz) min_khz = v;
        if (v > max_khz) max_khz = v;
        valid++;
    }
    if (valid < 2) {
        fprintf(stderr, "[affinity] skipped: only %d cpufreq cores probed\n", valid);
        return;
    }
    if (min_khz >= 2400000UL || max_khz <= min_khz) {
        fprintf(stderr, "[affinity] skipped: all-big-core or narrow-gap SoC (min %lu kHz, max %lu kHz)\n",
                min_khz, max_khz);
        return;
    }
    cpu_set_t mask;
    CPU_ZERO(&mask);
    unsigned long long bits = 0;
    int big = 0;
    for (int i = 0; i < 32; i++) {
        if (khz[i] > min_khz) {
            CPU_SET(i, &mask);
            bits |= 1ULL << i;
            big++;
        }
    }
    if (big < 3) {
        fprintf(stderr, "[affinity] skipped: only %d big/prime cores (>%lu kHz, max %lu kHz)\n",
                big, min_khz, max_khz);
        return;
    }
    cpu_set_t little;
    CPU_ZERO(&little);
    unsigned long long little_bits = 0;
    int little_count = 0;
    for (int i = 0; i < 32; i++) {
        if (khz[i] == min_khz) {
            CPU_SET(i, &little);
            little_bits |= 1ULL << i;
            little_count++;
        }
    }
    s_big_mask = mask;
    s_big_mask_bits = bits;
    s_big_count = big;
    s_has_big_mask = true;
    s_little_mask = little;
    s_little_mask_bits = little_bits;
    s_little_count = little_count;
    s_has_little_mask = little_count > 0;
}

static bool role_needs_big_cores(const char* role)
{
    if (!role || !*role) return true;
    static const char* const critical[] = {
        "frame-clock", "guest-main", "spurs-job", "CRI Server", "CriThread",
        "_fiberRuntime", "FiberFunc"
    };
    for (size_t i = 0; i < sizeof critical / sizeof critical[0]; i++)
        if (strstr(role, critical[i])) return true;
    return false;
}

void pin_current_thread(const char* role)
{
    if (env_off("DCP3_CPU_AFFINITY")) return;
    std::call_once(s_probe_once, probe_big_cores);
    if (!s_has_big_mask) return;
    const bool big = role_needs_big_cores(role);
    const cpu_set_t* mask = (!big && s_has_little_mask) ? &s_little_mask : &s_big_mask;
    const int count = (!big && s_has_little_mask) ? s_little_count : s_big_count;
    const unsigned long long bits = (!big && s_has_little_mask) ? s_little_mask_bits : s_big_mask_bits;
    const int tid = (int)syscall(SYS_gettid);
    if (sched_setaffinity(0, sizeof *mask, mask) == 0) {
        fprintf(stderr, "[affinity] pinned %s (tid %d) to %d %scores (mask 0x%llx)\n",
                role ? role : "thread", tid, count,
                (!big && s_has_little_mask) ? "little " : "big/prime ", bits);
    }
}

/* ---- Adreno Turbo Mode --------------------------------------------------- */

constexpr uint64_t kTurboOffsetsUs[] = { 450000ULL, 1000000ULL, 1600000ULL };
constexpr int kTurboSteps = (int)(sizeof kTurboOffsetsUs / sizeof kTurboOffsetsUs[0]);
constexpr uint64_t kTurboKeepaliveUs = 2000000ULL;

std::mutex s_turbo_mu;
std::atomic<bool> s_turbo_wanted{false};
std::atomic<bool> s_turbo_active{false};
std::atomic<bool> s_turbo_suspended{false};
uint64_t s_turbo_base_us = 0;
int s_turbo_step = 0;
std::atomic<uint64_t> s_turbo_next_us{0};
std::atomic<bool> s_turbo_supported_known{false};
std::atomic<bool> s_turbo_supported{false};
std::atomic<bool> s_turbo_atexit{false};

bool turbo_enabled()
{
    return env_on("DCP3_ADRENO_TURBO");
}

bool turbo_supported()
{
    if (!s_turbo_supported_known.load(std::memory_order_acquire)) {
        s_turbo_supported.store(access("/dev/kgsl-3d0", F_OK) == 0, std::memory_order_relaxed);
        s_turbo_supported_known.store(true, std::memory_order_release);
    }
    return s_turbo_supported.load(std::memory_order_relaxed);
}

void arm_turbo_schedule_locked(uint64_t now_us)
{
    s_turbo_base_us = now_us;
    s_turbo_step = 0;
    s_turbo_next_us.store(now_us + kTurboOffsetsUs[0], std::memory_order_release);
}

void turbo_release();

void turbo_apply()
{
    if (!turbo_enabled()) return;
    if (!turbo_supported()) {
        static std::atomic<bool> logged{false};
        if (!logged.exchange(true, std::memory_order_acq_rel))
            fprintf(stderr, "[turbo] Adreno Turbo unavailable on this GPU\n");
        return;
    }
    if (!s_turbo_atexit.exchange(true, std::memory_order_acq_rel))
        std::atexit(turbo_release);
    std::lock_guard<std::mutex> lk(s_turbo_mu);
    s_turbo_suspended.store(false, std::memory_order_release);
    s_turbo_wanted.store(true, std::memory_order_release);
    adrenotools_set_turbo(true);
    arm_turbo_schedule_locked(mono_us());
    if (!s_turbo_active.exchange(true, std::memory_order_acq_rel)) {
        fprintf(stderr, "[turbo] Adreno Turbo Mode on (GPU held at its highest clocks)\n");
    }
}

void turbo_suspend()
{
    std::lock_guard<std::mutex> lk(s_turbo_mu);
    s_turbo_suspended.store(true, std::memory_order_release);
    s_turbo_next_us.store(0, std::memory_order_release);
    if (!s_turbo_active.exchange(false, std::memory_order_acq_rel)) return;
    if (turbo_enabled() && turbo_supported()) {
        adrenotools_set_turbo(false);
        fprintf(stderr, "[turbo] Adreno Turbo Mode suspended\n");
    }
}

void turbo_release()
{
    std::lock_guard<std::mutex> lk(s_turbo_mu);
    s_turbo_wanted.store(false, std::memory_order_release);
    s_turbo_suspended.store(false, std::memory_order_release);
    s_turbo_next_us.store(0, std::memory_order_release);
    if (!s_turbo_active.exchange(false, std::memory_order_acq_rel)) return;
    if (turbo_enabled() && turbo_supported()) {
        adrenotools_set_turbo(false);
        fprintf(stderr, "[turbo] Adreno Turbo Mode off\n");
    }
}

void turbo_tick()
{
    if (!s_turbo_wanted.load(std::memory_order_acquire) ||
        s_turbo_suspended.load(std::memory_order_acquire))
        return;
    const uint64_t due = s_turbo_next_us.load(std::memory_order_acquire);
    if (!due) return;
    const uint64_t now_us = mono_us();
    if (now_us < due) return;
    std::lock_guard<std::mutex> lk(s_turbo_mu);
    if (!s_turbo_wanted.load(std::memory_order_relaxed) ||
        s_turbo_suspended.load(std::memory_order_relaxed))
        return;
    const uint64_t locked_due = s_turbo_next_us.load(std::memory_order_relaxed);
    if (!locked_due || now_us < locked_due) return;
    if (!turbo_enabled() || !turbo_supported()) return;
    adrenotools_set_turbo(true);
    s_turbo_step++;
    while (s_turbo_step < kTurboSteps &&
           s_turbo_base_us + kTurboOffsetsUs[s_turbo_step] <= now_us)
        s_turbo_step++;
    const uint64_t next_us = (s_turbo_step < kTurboSteps)
        ? s_turbo_base_us + kTurboOffsetsUs[s_turbo_step]
        : now_us + kTurboKeepaliveUs;
    s_turbo_next_us.store(next_us, std::memory_order_release);
}

void adpf_reset_clock()
{
    std::lock_guard<std::mutex> lk(s_mu);
    s_last_target_ns = 0;
    s_last_report_ns = 0;
    s_pending_max_actual_ns = 0;
    s_last_present_ns.store(0, std::memory_order_release);
}

void perf_atexit()
{
    ::dcps3_android_perf_shutdown();
}

} /* namespace */

extern "C" void dcps3_android_perf_register_thread(const char* role)
{
    pin_current_thread(role);
    const int32_t tid = (int32_t)syscall(SYS_gettid);
    if (tid <= 0) return;
    if (env_off("DCP3_ADPF")) return;
    std::lock_guard<std::mutex> lk(s_mu);
    if (s_shutdown) return;
    for (int i = 0; i < s_ntids; i++)
        if (s_tids[i] == tid) return;
    if (s_ntids >= kMaxTids) {
        prune_dead_tids_locked();
        if (s_ntids >= kMaxTids) return;
    }
    s_tids[s_ntids++] = tid;
    if (s_session && s_api.setThreads) {
        const int rc = set_threads_with_prune_locked();
        if (rc != 0)
            fprintf(stderr, "[adpf] setThreads failed (%d) with %d threads\n", rc, s_ntids);
    }
}

extern "C" void dcps3_android_perf_set_target_ns(int64_t ns)
{
    if (ns <= 0) return;
    s_target_ns.store(ns, std::memory_order_release);
}

extern "C" void dcps3_android_perf_start(void)
{
    static std::atomic<bool> started{false};
    if (started.exchange(true, std::memory_order_acq_rel)) return;
    std::atexit(perf_atexit);
    turbo_apply();
}

extern "C" void dcps3_android_perf_frame(void)
{
    const uint64_t now = (uint64_t)mono_ns();
    const uint64_t prev = s_last_present_ns.exchange(now, std::memory_order_acq_rel);
    if (!prev || now <= prev) return;
    int64_t actual_ns = (int64_t)(now - prev);
    int64_t target_ns = s_target_ns.load(std::memory_order_acquire);
    if (target_ns <= 0) target_ns = 16666667LL;

    std::lock_guard<std::mutex> lk(s_mu);
    if (s_shutdown) return;
    if (!s_init_attempted) init_adpf_locked();
    if (!s_manager) return;
    if (!s_session) {
        prune_dead_tids_locked();
        if (s_ntids <= 0) return;
        s_session = s_api.createSession(s_manager, s_tids, (size_t)s_ntids, target_ns);
        if (!s_session) {
            prune_dead_tids_locked();
            if (s_ntids > 0)
                s_session = s_api.createSession(s_manager, s_tids, (size_t)s_ntids, target_ns);
        }
        if (!s_session) {
            fprintf(stderr, "[adpf] session create failed for %d threads\n", s_ntids);
            s_manager = nullptr;
            dlclose(s_lib);
            s_lib = nullptr;
            s_api = {};
            return;
        }
        s_last_target_ns = target_ns;
        s_last_report_ns = 0;
        s_pending_max_actual_ns = 0;
        fprintf(stderr, "[adpf] session started (%d threads, target %.2f ms, preferred_rate %lld ns)\n",
                s_ntids, (double)target_ns / 1e6, (long long)s_preferred_rate_ns);
    }
    if (target_ns != s_last_target_ns) {
        const int rc = s_api.updateTargetWorkDuration(s_session, target_ns);
        if (rc != 0) {
            close_stale_session_locked("updateTargetWorkDuration", rc);
            return;
        }
        s_last_target_ns = target_ns;
    }
    if (actual_ns < kMinActualNs) actual_ns = kMinActualNs;
    else if (actual_ns > kMaxActualNs) actual_ns = kMaxActualNs;
    const int64_t now_ns = mono_ns();
    if (s_preferred_rate_ns > 0 && s_last_report_ns > 0) {
        /* Keep a slow frame's report from being discarded between samples. */
        const int64_t min_interval = (s_preferred_rate_ns * 3) / 4;
        if (now_ns - s_last_report_ns < min_interval) {
            if (actual_ns > s_pending_max_actual_ns) s_pending_max_actual_ns = actual_ns;
            return;
        }
    }
    if (s_pending_max_actual_ns > actual_ns) actual_ns = s_pending_max_actual_ns;
    s_pending_max_actual_ns = 0;
    const int rc = s_api.reportActualWorkDuration(s_session, actual_ns);
    if (rc != 0) {
        close_stale_session_locked("reportActualWorkDuration", rc);
        return;
    }
    s_last_report_ns = now_ns;
}

extern "C" void dcps3_android_perf_tick(void)
{
    turbo_tick();
}

extern "C" void dcps3_android_perf_shutdown(void)
{
    {
        std::lock_guard<std::mutex> lk(s_mu);
        if (s_shutdown) return;
        s_shutdown = true;
        if (s_session && s_api.closeSession) {
            s_api.closeSession(s_session);
            s_session = nullptr;
        }
        s_manager = nullptr;
        s_api = {};
        if (s_lib) {
            dlclose(s_lib);
            s_lib = nullptr;
        }
    }
    turbo_release();
}

/* Strong overrides of the toolkit's weak Android lifecycle hooks. */
extern "C" void dod3_android_on_background(void)
{
    turbo_suspend();
    adpf_reset_clock();
}

extern "C" void dod3_android_on_foreground(void)
{
    turbo_apply();
    adpf_reset_clock();
}

extern "C" void dod3_android_on_focus_gained(void)
{
    turbo_apply();
    adpf_reset_clock();
}

#endif /* __ANDROID__ */
