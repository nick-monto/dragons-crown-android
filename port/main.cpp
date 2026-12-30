/*
 * ps3recomp game project -- entry point.
 *
 * The runner allocates the flat guest VM, loads the EBOOT named on the command
 * line, installs the runtime PPU translator/HLE handlers, starts the frame
 * clock, and dispatches the entry OPD. PPU code is decoded and JIT-compiled at
 * runtime by ppu_jit.cpp with ppu_interp.cpp as the fallback; no static PPU
 * lift is compiled into the binary.
 *
 * ppu_load_elf, ppu_hle_init, ppu_sysprx_register, ppu_fs_register,
 * lv2_init_syscalls and ppu_run come from the toolkit, compiled into this
 * project from PS3RECOMP_DIR (see CMakeLists.txt). What is left here is the
 * part a port owns: which backend to present through, how the frame clock is
 * paced, and whatever diagnostics the title turns out to need.
 *
 * runtime/ppu/tests/boot_main.cpp in the toolkit is the same boot in its
 * fully-instrumented form -- crash filter, hang watchdog, guest-PC sampling
 * profiler. Read it when a boot goes wrong; copy from it what the title
 * needs. It is deliberately not what a fresh project starts with.
 *
 * The one part that IS duplicated from it is the frame clock below, because a
 * port is expected to change its pacing and a shared one would be the wrong
 * shape for that. It was copied faithfully, comments and all. If a pacing bug
 * is fixed in one of the two, look at the other.
 *
 * This builds on Windows, macOS and Linux. CI builds and runs it against the
 * boot smoke title on the last two, and compile-checks it against clang-cl on
 * the first (tools/check_ppu_scaffold.py).
 */

/* The Win32 names -- Sleep, GetTickCount64, CreateThread, InterlockedIncrement,
 * VirtualAlloc, the scalar typedefs -- from one place. On Windows this is a
 * passthrough to <windows.h>; off Windows the toolkit's shim supplies the same
 * names over pthreads and mmap, so the call sites below are written once. */
#include "win32_compat.h"

#include "port_extension.h"   /* optional build extensions (PORT_EXTENSIONS) */
#include "ppu_runtime.h"
#include "ppu_jit.h"
#include "spu_jit.h"

#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <pthread.h>
#include <ctype.h>
#include <dirent.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#endif

#ifndef _WIN32
#include "guest_arena.h"   /* the 4 GB aligned guest arena, see alloc_guest_vm */
#endif

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>   /* the main thread's run loop, see run_guest */
#include <pthread.h>
#endif

#ifdef _WIN32
/* timeBeginPeriod: <windows.h> arrives with WIN32_LEAN_AND_MEAN set, which
 * excludes the multimedia timer API, so it is asked for by name -- and after
 * windows.h, since timeapi.h uses UINT. No shim exists off Windows because
 * there is nothing to shim: the 15.6 ms default timer granularity this works
 * around is a Windows problem. */
#include <timeapi.h>
#endif

/* ---------------------------------------------------------------------------
 * What the scaffold gives this file
 * -----------------------------------------------------------------------*/
extern "C" {
uint32_t ppu_load_elf(const char* path);      /* ELF -> guest RAM, returns entry OPD */
void     ppu_hle_init(void);                  /* firmware import NID -> HLE handler */
void     ppu_sysprx_register(void);           /* boot-critical CRT (sys_initialize_tls, ...) */
void     ppu_fs_register(void);               /* cellFs over the real game directory */
void     lv2_init_syscalls(void);             /* the lv2 syscall table */
int      ppu_run(uint32_t entry_opd, uint32_t stack_top);
void     cellGame_init_from_paramsfo(const char* sfo_path);

extern const char* ppu_vfs_root;              /* host dir the PS3 mount points map into */
void     ps3_host_quit(const char* why);      /* cellSysutil.c: REQUEST_EXITGAME, then exit 0 */

/* sys_ppu_thread.c: the main thread's stack, as sys_ppu_thread_get_stack_information
 * reports it. Left at 0 it names VM_STACK_BASE, the first created thread's stack. */
extern uint32_t g_ppu_main_stack_addr;
extern uint32_t g_ppu_main_stack_size;

/* The status the guest handed to sys_process_exit. A title that exits that way
 * never returns through ppu_run, so this is only read on the path where the
 * entry function unwound instead. */
extern int     g_sys_process_exit_called;
extern int32_t g_sys_process_exit_code;

/* Host-provided symbols the runtime and the HLE libraries link against. */
uint8_t* vm_base = nullptr;
extern uint32_t ppu_vm_size;                  /* ppu_loader.cpp: the OOB guard */

/* Guest-callback dispatch. g_ps3_guest_caller is the hook the HLE runtime
 * calls back into translated code through -- cellSysutil events and the GCM
 * vblank/flip handlers. ppu_guest_call does the OPD -> dispatch. */
typedef void (*ps3_guest_caller_fn)(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                    uint64_t, uint64_t, uint64_t, uint64_t);
extern ps3_guest_caller_fn g_ps3_guest_caller;
uint64_t ppu_guest_call(uint32_t, uint64_t, uint64_t, uint64_t, uint64_t,
                        uint64_t, uint64_t, uint64_t, uint64_t);

/* The GCM half of the frame clock. */
void     cellGcmTickVBlank(void);
void     cellGcmTickFlip(void);
int      cellGcm_take_flip_pending(void);
void     cellGcm_rsx_process_fifo(void);      /* drain get -> put */
void     cellGcm_fifo_kick_wait(unsigned ms); /* idle wait, woken by a kick */
unsigned cellGcm_flip_request_count(void);
void     ppu_report_guest_lrs(void);
void     ppu_report_thread_summary(void);
void     ps3_fiber_dump(void);
int      ppu_waitprof_on(void);
void     ppu_waitprof_report(double window_s);
extern "C" void dcps3_ppu_prof_report(double window_s);
extern uint32_t    g_last_hle_nid;
extern const char* g_last_hle_name;
extern const char* g_hle_inflight[64];
extern uint32_t    g_sc_inflight[64];
extern volatile LONG     g_spurs_job_inflight;
extern volatile LONG     g_spurs_job_total;
extern volatile uint32_t g_spurs_job_last_ea;
extern volatile LONG     g_spurs_job_last_image;
int      spurs_job_active_age_ms(void);
void     spurs_job_report_active(uint32_t job_ea);
}

/* ---------------------------------------------------------------------------
 * RSX present backend
 * -----------------------------------------------------------------------*/
/* D3D12 on Windows, Metal on Apple, and the null backend's headless software
 * path anywhere else -- the same selection runtime/host/host_posix.c and the
 * toolkit's boot harness make. All three expose the same three entry points,
 * so the frame clock below is backend-agnostic. */
#if defined(_WIN32)
extern "C" int  rsx_d3d12_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_d3d12_backend_present(void);
extern "C" int  rsx_d3d12_backend_pump_messages(void);
#  define rsx_backend_init    rsx_d3d12_backend_init
#  define rsx_backend_present rsx_d3d12_backend_present
#  define rsx_backend_pump    rsx_d3d12_backend_pump_messages
#  define RSX_BACKEND_NAME    "D3D12"
#elif defined(__APPLE__)
extern "C" int  rsx_metal_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_metal_backend_present(void);
extern "C" int  rsx_metal_backend_pump_messages(void);
#  define rsx_backend_init    rsx_metal_backend_init
#  define rsx_backend_present rsx_metal_backend_present
#  define rsx_backend_pump    rsx_metal_backend_pump_messages
#  define RSX_BACKEND_NAME    "Metal"
#elif defined(PS3RECOMP_VULKAN_ENGINE_SDL)
/* Linux/Android: the register-file draw engine over Vulkan in an SDL3 window
 * (ps3recomp/libs/video/rsx_vulkan_engine.c). A present shows the buffer
 * cellGcmSys says the guest flipped to. */
#include "rsx_vulkan_engine.h"
extern "C" void rsx_draw_engine_present_buffer(uint32_t buffer_id);
extern "C" uint32_t cellGcmGetCurrentDisplayBufferId(void);
static void rsx_vulkan_present(void)
{
    rsx_draw_engine_present_buffer(cellGcmGetCurrentDisplayBufferId());
}
#  define rsx_backend_init    rsx_vulkan_engine_init
#  define rsx_backend_present rsx_vulkan_present
#  define rsx_backend_pump    rsx_vulkan_engine_pump_messages
#  define RSX_BACKEND_NAME    "Vulkan"
#elif defined(PS3RECOMP_RSX_VULKAN)
extern "C" int  rsx_vulkan_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_vulkan_backend_present(void);
extern "C" int  rsx_vulkan_backend_pump_messages(void);
#  define rsx_backend_init    rsx_vulkan_backend_init
#  define rsx_backend_present rsx_vulkan_backend_present
#  define rsx_backend_pump    rsx_vulkan_backend_pump_messages
#  define RSX_BACKEND_NAME    "Vulkan"
#else
extern "C" int  rsx_null_backend_init(uint32_t w, uint32_t h, const char* title);
extern "C" void rsx_null_backend_present(void);
extern "C" int  rsx_null_backend_pump_messages(void);
#  define rsx_backend_init    rsx_null_backend_init
#  define rsx_backend_present rsx_null_backend_present
#  define rsx_backend_pump    rsx_null_backend_pump_messages
#  define RSX_BACKEND_NAME    "null (headless software)"
#endif

/* ---------------------------------------------------------------------------
 * Configuration
 * -----------------------------------------------------------------------*/
/* The flat VM must span every region the PS3 memory map uses, not just the
 * game image: sys_ppu_thread_create puts thread stacks at 0xD0000000, so a
 * smaller arena makes every spawned thread's stack access out of bounds. */
#define VM_SIZE       0x100010000ull   /* the full 32-bit guest space + a 64K guard */
#define STACK_TOP     0x0FF00000u      /* main-thread stack, below the 0x10000000 segment */
#define STACK_SIZE    0x00100000u      /* what the main thread is told it has */
#define WINDOW_WIDTH  1280
#define WINDOW_HEIGHT 720

/* ---------------------------------------------------------------------------
 * Frame clock
 * -----------------------------------------------------------------------*/
/* On real hardware the RSX raises a vblank interrupt about 60 times a second
 * and that is what drives the game's frame loop. With no RSX it is synthesized
 * here: a host thread calls cellGcmTickVBlank/TickFlip, which invoke the
 * handlers the guest registered, and drains the GCM FIFO. Without this the
 * title initialises, registers its handlers and then waits forever.
 *
 * The ticks are driven off real elapsed time rather than off how long present()
 * took. A hidden or occluded window makes present block hard, and pacing the
 * ticks behind it paces the whole game behind it. */
static volatile LONG g_frames_presented = 0;

/* Frames handed to the backend at a guest FLIP boundary -- one per frame the
 * guest actually finished. The presents made before the guest's first flip, so
 * a fresh window is not left blank through a long boot, carry no guest frame
 * and are deliberately not counted. */
extern "C" unsigned ppu_boot_frames_presented(void)
{
    return (unsigned)g_frames_presented;
}

#if defined(__ANDROID__)
extern "C" void ps3_android_driver_boot_ok(void);
extern "C" void ps3_android_driver_boot_failed(void);
#include "android_perf.h"
#endif

static uint64_t perf_now_ns(void)
{
#ifdef _WIN32
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)freq.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

#ifndef _WIN32
/* Per-thread CPU usage from /proc, so a single-threaded PPU bottleneck is
 * visible instead of only the process-wide total. */
struct ThreadCpuEnt {
    uint64_t ticks = 0;
    char name[32] = "";
};
static std::unordered_map<int, ThreadCpuEnt> s_thread_cpu_prev;

static uint64_t read_thread_cpu(int tid, char* name, size_t name_sz)
{
    if (name && name_sz) name[0] = 0;
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/comm", tid);
    FILE* f = fopen(path, "r");
    if (f) {
        if (fgets(name, (int)name_sz, f)) {
            size_t n = strlen(name);
            while (n && (name[n - 1] == '\n' || name[n - 1] == '\r')) name[--n] = 0;
        }
        fclose(f);
    }
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    f = fopen(path, "r");
    if (!f) return 0;
    char buf[1024];
    const char* line = fgets(buf, sizeof buf, f);
    fclose(f);
    if (!line) return 0;
    char* rp = strrchr(buf, ')');
    if (!rp || !rp[1]) return 0;
    char* save = nullptr;
    char* tok = strtok_r(rp + 2, " ", &save);
    uint64_t ut = 0, st = 0;
    for (int idx = 0; tok && idx <= 12; idx++) {
        if (idx == 11) ut = strtoull(tok, nullptr, 10);
        if (idx == 12) st = strtoull(tok, nullptr, 10);
        tok = strtok_r(nullptr, " ", &save);
    }
    return ut + st;
}

static void report_thread_cpu(double window_s)
{
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    struct Ent { int tid; double ms_s; char name[32]; };
    std::vector<Ent> cur;
    const long hz = sysconf(_SC_CLK_TCK);
    const double div = (hz > 0 ? (double)hz : 100.0) * (window_s > 0 ? window_s : 1.0);
    struct dirent* de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        const int tid = atoi(de->d_name);
        char name[32];
        const uint64_t ticks = read_thread_cpu(tid, name, sizeof name);
        if (!ticks && !name[0]) continue;
        auto it = s_thread_cpu_prev.find(tid);
        double ms_s = 0.0;
        if (it != s_thread_cpu_prev.end() && ticks >= it->second.ticks)
            ms_s = (double)(ticks - it->second.ticks) * 1000.0 / div;
        Ent e{tid, ms_s, ""};
        snprintf(e.name, sizeof e.name, "%s", name[0] ? name : "?");
        cur.push_back(e);
        s_thread_cpu_prev[tid].ticks = ticks;
        snprintf(s_thread_cpu_prev[tid].name, sizeof s_thread_cpu_prev[tid].name, "%s", e.name);
    }
    closedir(d);
    std::sort(cur.begin(), cur.end(), [](const Ent& a, const Ent& b) { return a.ms_s > b.ms_s; });
    char line[512];
    int off = snprintf(line, sizeof line, "[cpu] %.1fs", window_s);
    int shown = 0;
    for (const auto& e : cur) {
        if (e.ms_s < 10.0 || shown >= 8) break;
        off += snprintf(line + off, sizeof line - (size_t)off,
                        " %s(tid=%d)=%.0fms/s", e.name, e.tid, e.ms_s);
        shown++;
        if (off > (int)sizeof line - 64) break;
    }
    fprintf(stderr, "%s\n", line);
}
#endif

/* Process CPU time (all threads): the raw cost behind a frame rate, to tell
 * whether a 60 fps cap is leaving headroom for a higher target or the host is
 * already saturated. */
static uint64_t process_cpu_ns(void)
{
#ifdef _WIN32
    FILETIME creation, exit_time, kernel, user;
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel, &user))
        return 0;
    ULARGE_INTEGER k, u;
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime;
    return (uint64_t)(k.QuadPart + u.QuadPart) * 100ull;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

/* Frame-clock timing counters. Only the frame clock thread touches them. */
static uint64_t g_present_calls = 0;
static uint64_t g_present_ns_sum = 0;
static uint64_t g_present_ns_max = 0;

static void present_guest_frame(void)
{
    const uint64_t t0 = perf_now_ns();
    rsx_backend_present();
    const uint64_t dt = perf_now_ns() - t0;
#if defined(__ANDROID__)
    dcps3_android_perf_frame();
#endif
    g_present_calls++;
    g_present_ns_sum += dt;
    if (dt > g_present_ns_max) g_present_ns_max = dt;
#if defined(__ANDROID__)
    ps3_android_driver_boot_ok();
#endif
    /* This thread increments and guest threads read, so interlocked rather
     * than a volatile ++, which on arm64 is neither atomic nor a fence. */
    InterlockedIncrement(&g_frames_presented);
}

#ifndef _WIN32
/* Lightweight hang diagnostics for the port. The full unwind sampler in
 * runtime/ppu/tests/boot_main.cpp is Windows-only; on Android the useful
 * question is which guest threads stopped moving and what they wait in. That
 * is answered from the runtime's existing registries (guest LRs and HLE /
 * syscall in-flight slots), without stopping any guest thread. */
static void watchdog_dump(const char* why, uint64_t uptime_ms, uint64_t stall_ms)
{
    const unsigned flips = cellGcm_flip_request_count();
    const unsigned frames = ppu_boot_frames_presented();
    const long total = (long)g_spurs_job_total;
    const long inflight = (long)g_spurs_job_inflight;
    const uint32_t last_ea = g_spurs_job_last_ea;
    const long last_img = (long)g_spurs_job_last_image;
    const int job_age_ms = spurs_job_active_age_ms();

    fprintf(stderr,
            "[watchdog] %s: uptime=%.1fs stall=%.1fs flips=%u guest_frames=%u "
            "present_calls=%llu spurs_jobs=%ld inflight=%ld job_age=%dms last_job=0x%08X img=%ld\n",
            why, (double)uptime_ms / 1000.0, (double)stall_ms / 1000.0,
            flips, frames, (unsigned long long)g_present_calls,
            total, inflight, job_age_ms, last_ea, last_img);
    fprintf(stderr, "[watchdog] last HLE call = 0x%08X (%s)\n",
            (unsigned)g_last_hle_nid, g_last_hle_name ? g_last_hle_name : "?");
    if (job_age_ms >= 0) spurs_job_report_active(last_ea);

    int any = 0;
    for (unsigned t = 0; t < 64; t++) {
        const char* in = g_hle_inflight[t];
        const unsigned sc = g_sc_inflight[t];
        if (!in && !sc) continue;
        if (!any) {
            fprintf(stderr, "[watchdog] guest threads inside HLE/syscalls:\n");
            any = 1;
        }
        if (in && sc)
            fprintf(stderr, "[watchdog]   guest-tid %-3u in %s (syscall %u)\n", t, in, sc);
        else if (in)
            fprintf(stderr, "[watchdog]   guest-tid %-3u in %s\n", t, in);
        else
            fprintf(stderr, "[watchdog]   guest-tid %-3u in syscall %u\n", t, sc);
    }
    if (!any) fprintf(stderr, "[watchdog] no guest thread is inside an HLE or syscall\n");
    fprintf(stderr, "[watchdog] guest threads, by guest lr:\n");
    ppu_report_guest_lrs();
    fflush(stderr);
}

static void* watchdog_thread(void*)
{
    const char* env = getenv("PS3_WATCHDOG");
    if (env && (!strcmp(env, "0") || !strcmp(env, "off"))) return nullptr;

    unsigned stall_ms = 15000;
    if (const char* e = getenv("PS3_WATCHDOG_STALL_MS")) {
        const long v = atol(e);
        if (v >= 1000 && v <= 3600000) stall_ms = (unsigned)v;
    }

    const uint64_t start = GetTickCount64();
    uint64_t last_progress = start;
    unsigned last_flips = cellGcm_flip_request_count();
    unsigned last_frames = ppu_boot_frames_presented();
    int stalled = 0;
    int dumps = 0;
    uint64_t next_dump = 0;

    for (;;) {
        Sleep(500);
        const uint64_t now = GetTickCount64();
        const unsigned flips = cellGcm_flip_request_count();
        const unsigned frames = ppu_boot_frames_presented();
        const int job_age_ms = spurs_job_active_age_ms();
        if (flips != last_flips || frames != last_frames) {
            const uint64_t stalled_for = now - last_progress;
            last_flips = flips;
            last_frames = frames;
            last_progress = now;
            if (stalled) {
                fprintf(stderr, "[watchdog] progress resumed after %.1fs\n",
                        (double)stalled_for / 1000.0);
                fflush(stderr);
                stalled = 0;
                dumps = 0;
            }
        }
        if (!stalled) {
            if (now - last_progress < stall_ms && job_age_ms < 1000) continue;
            stalled = 1;
            dumps = 0;
            next_dump = now;
        }
        if (dumps >= 3 || now < next_dump) continue;
        watchdog_dump(dumps == 0 ? "no frame progress" : "still no frame progress",
                      now - start, now - last_progress);
        dumps++;
        next_dump = now + (dumps == 1 ? 5000u : 30000u);
    }
    return nullptr;
}

static void watchdog_start(void)
{
    pthread_t th;
    if (pthread_create(&th, nullptr, watchdog_thread, nullptr) == 0)
        pthread_detach(th);
}
#endif

static DWORD WINAPI frame_clock(LPVOID)
{
    const char* title = getenv("PS3_TITLE");
    if (!title || !*title) title = "ps3recomp";

    double vblank_hz = 60.0;
    if (const char* e = getenv("PS3_VBLANK_HZ"); e && *e) {
        const double v = atof(e);
        if (v >= 30.0 && v <= 240.0) vblank_hz = v;
        else fprintf(stderr, "[fps] PS3_VBLANK_HZ=%s ignored (30-240)\n", e);
    }
    const uint64_t vblank_ns = (uint64_t)(1000000000.0 / vblank_hz + 0.5);
#if defined(__ANDROID__)
    dcps3_android_perf_register_thread("frame-clock");
    dcps3_android_perf_set_target_ns((int64_t)vblank_ns);
#endif

    int rsx_ok = (rsx_backend_init(WINDOW_WIDTH, WINDOW_HEIGHT, title) == 0);
    fprintf(stderr, "[rsx] %s backend init %s\n", RSX_BACKEND_NAME,
            rsx_ok ? "OK -- window open" : "FAILED");
    fprintf(stderr, "[fps] frame clock %.2f Hz%s\n", vblank_hz,
            vblank_hz < 59.0 || vblank_hz > 61.0 ? " (experimental: game speed may change)" : "");
#if defined(__ANDROID__)
    if (rsx_ok) dcps3_android_perf_start();
#endif
#ifndef _WIN32
    watchdog_start();
#endif
#if defined(__ANDROID__)
    if (!rsx_ok) {
        const char* driver = getenv("RSX_VULKAN_DRIVER");
        if (driver && *driver) {
            ps3_android_driver_boot_failed();
            fprintf(stderr, "[android] custom driver '%s' failed to start; "
                            "exiting for safe-mode fallback on next launch\n", driver);
            fflush(stderr);
            exit(1);
        }
    }
#endif

    unsigned  last_flip = 0;
    uint64_t next_tick = perf_now_ns();
    ULONGLONG perf_prev_ms = GetTickCount64();
    ULONGLONG perf_next_ms = perf_prev_ms + 5000;
    uint64_t perf_prev_calls = g_present_calls;
    uint64_t perf_prev_sum = g_present_ns_sum;
    uint64_t perf_prev_cpu = process_cpu_ns();
    unsigned perf_prev_frames = ppu_boot_frames_presented();
    unsigned perf_prev_flips = cellGcm_flip_request_count();
    long     perf_prev_jobs = (long)g_spurs_job_total;

    for (;;) {
        /* Wait on the FIFO kick event, not a flat Sleep: the runtime signals
         * it when the guest needs the walker now (a dry fence queue, a ring
         * recycle, and, opted in, an SPU write of put). Wait no longer than
         * the next tick, with 1 ms resolution so 120 Hz is not quantised. */
        {
            const uint64_t pre = perf_now_ns();
            if (next_tick > pre) {
                unsigned wait_ms = 4;
                const uint64_t us = (next_tick - pre + 999ull) / 1000ull;
                if (us < 4000ull) wait_ms = us ? (unsigned)((us + 999ull) / 1000ull) : 1u;
                cellGcm_fifo_kick_wait(wait_ms);
            }
        }
        uint64_t now_ns = perf_now_ns();
#if defined(__ANDROID__)
        dcps3_android_perf_tick();
#endif

        int fired = 0;
        while ((long long)(now_ns - next_tick) >= 0 && fired < 240) {
            cellGcmTickVBlank();
            cellGcmTickFlip();
            /* Present a pending flip BEFORE draining any further. The flip
             * fires at a get==put frame boundary on the guest thread, so the
             * batch held right now is exactly the completed frame; presenting
             * after the drain races the guest's next-frame writes and shows a
             * mixed one. */
            if (rsx_ok && cellGcm_take_flip_pending()) {
                present_guest_frame();
                last_flip = cellGcm_flip_request_count();
            }
            /* Drain the FIFO every tick. This is what writes the RSX sync-fence
             * labels the game's per-frame logic blocks on, so it has to keep
             * advancing at 60 Hz even while present() throttles. */
            if (rsx_ok) cellGcm_rsx_process_fifo();
            next_tick += vblank_ns;
            fired++;
        }
        if (fired >= 240) next_tick = now_ns;   /* fell too far behind -- resync */
        if (auto poll = port_extension()->frame_poll) poll();

        /* Drain at the outer cadence too, not only on the 16 ms tick: titles
         * fence every render pass on a label the drain writes, and one wave of
         * those at 16 ms apiece paces the guest into single-figure frame rates.
         * The real RSX writes them in microseconds. */
        if (rsx_ok) {
            if (cellGcm_take_flip_pending()) {
                present_guest_frame();
                last_flip = cellGcm_flip_request_count();
            }
            cellGcm_rsx_process_fifo();

            if (rsx_backend_pump() != 0) {
                rsx_ok = 0;              /* window closed */
                /* ...so quit, as the console's Quit Game does, instead of
                 * leaving the game running with no window. */
                ps3_host_quit("window closed");
                continue;
            }
            /* Present on a guest flip. A present on a fixed clock can catch the
             * drain mid-frame and flash a partial one. Before the first flip
             * present freely, so the window is not blank during boot. */
            unsigned fc = cellGcm_flip_request_count();
            if (fc != last_flip) {
                present_guest_frame();
                last_flip = fc;
            } else if (fc == 0) {
                rsx_backend_present();
            }
        }

        const ULONGLONG perf_now = GetTickCount64();
        if ((long long)(perf_now - perf_next_ms) >= 0) {
            const unsigned frames = ppu_boot_frames_presented();
            const unsigned flips = cellGcm_flip_request_count();
            const uint64_t calls = g_present_calls;
            const uint64_t sum = g_present_ns_sum;
            const uint64_t max_ns = g_present_ns_max;
            const long jobs = (long)g_spurs_job_total;
            const uint64_t dcalls = calls - perf_prev_calls;
            const uint64_t dsum = sum - perf_prev_sum;
            const uint64_t cpu_now_ns = process_cpu_ns();
            double window_s = (double)(perf_now - perf_prev_ms) / 1000.0;
            if (window_s <= 0.0) window_s = 0.001;
            const double cpu_ms_s = cpu_now_ns >= perf_prev_cpu
                ? (double)(cpu_now_ns - perf_prev_cpu) / 1e6 / window_s : 0.0;
            const double cpu_cores = cpu_ms_s / 1000.0;
            fprintf(stderr,
                    "[perf] %.1fs frames=+%u (%u total, %.1f fps) flips=+%u (%u total) "
                    "present=+%llu avg=%.2fms max=%.2fms cpu=%.0fms/s (%.2f cores) spurs=+%ld "
                    "(total=%ld inflight=%ld last=0x%08X img=%ld)\n",
                    window_s, frames - perf_prev_frames, frames,
                    (double)(frames - perf_prev_frames) / window_s,
                    flips - perf_prev_flips, flips,
                    (unsigned long long)dcalls,
                    dcalls ? (double)dsum / (double)dcalls / 1e6 : 0.0,
                    (double)max_ns / 1e6, cpu_ms_s, cpu_cores,
                    jobs - perf_prev_jobs, jobs, (long)g_spurs_job_inflight,
                    (unsigned)g_spurs_job_last_ea, (long)g_spurs_job_last_image);
            if (ppu_waitprof_on()) ppu_waitprof_report(window_s);
            dcps3_ppu_prof_report(window_s);
#ifndef _WIN32
            report_thread_cpu(window_s);
#endif
            { const char* e = getenv("FIBER_DUMP");
              if (e && strcmp(e, "0"))
                  ps3_fiber_dump(); }
            { const char* e = getenv("THREAD_DUMP");
              if (e && strcmp(e, "0"))
                  ppu_report_thread_summary(); }
            fflush(stderr);
            g_present_ns_max = 0;
            perf_prev_ms = perf_now;
            perf_next_ms = perf_now + 5000;
            perf_prev_calls = calls;
            perf_prev_sum = sum;
            perf_prev_cpu = cpu_now_ns;
            perf_prev_frames = frames;
            perf_prev_flips = flips;
            perf_prev_jobs = jobs;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------------------
 * VFS root
 * -----------------------------------------------------------------------*/
/* Derive the directory holding PS3_GAME from the EBOOT path
 * <root>/PS3_GAME/USRDIR/EBOOT.elf -> <root>. $PS3_VFS_ROOT overrides. */
static char s_vfs_root[1024];

static void derive_vfs_root(const char* eboot)
{
    const char* env = getenv("PS3_VFS_ROOT");
    if (env && *env) { ppu_vfs_root = env; return; }

    strncpy(s_vfs_root, eboot, sizeof s_vfs_root - 1);
    for (char* p = s_vfs_root; *p; p++) if (*p == '\\') *p = '/';
    /* strip EBOOT.elf, USRDIR and PS3_GAME */
    for (int i = 0; i < 3; i++) { char* s = strrchr(s_vfs_root, '/'); if (s) *s = 0; }
    if (!s_vfs_root[0]) strcpy(s_vfs_root, ".");
    ppu_vfs_root = s_vfs_root;
}

/* ---------------------------------------------------------------------------
 * Guest VM
 * -----------------------------------------------------------------------*/
#ifdef _WIN32
/* Demand-paging for the flat VM: reserve the whole 4 GB guest space, which
 * costs no commit, and commit each 64 KB page on first access. Every 32-bit
 * guest offset is then valid, so a garbage guest pointer reads zero instead of
 * killing the process. Faults outside the arena fall through untouched. */
static LONG WINAPI vm_commit_veh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ULONG_PTR fault = ep->ExceptionRecord->ExceptionInformation[1];
        uintptr_t base  = (uintptr_t)vm_base;
        if (vm_base && fault >= base && fault < base + VM_SIZE) {
            void* page = (void*)(fault & ~(uintptr_t)0xFFFF);
            if (VirtualAlloc(page, 0x10000, MEM_COMMIT, PAGE_READWRITE))
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static bool alloc_guest_vm(void)
{
#ifdef _WIN32
    AddVectoredExceptionHandler(1, vm_commit_veh);
    vm_base = (uint8_t*)VirtualAlloc(NULL, VM_SIZE, MEM_RESERVE, PAGE_READWRITE);
    ppu_vm_size = 0;              /* the whole space is backed; no OOB guard needed */
#else
    /* No vectored exception handlers off Windows, so the arena is mapped up
     * front and lazily backed by the OS: only pages the title touches cost
     * anything. It spans the whole 32-bit space plus the guard, as on Windows.
     * It used to stop below 0xE0000000, but the raw SPU windows (local store
     * and problem-state registers, runtime/spu/spu_raw.c) live from there up.
     * Every load and store a title made into one was reported as an
     * out-of-bounds access and dropped, so a raw SPU was never loaded or
     * started, and sys_raw_spu_create, which clears the registers through
     * vm_base directly, wrote past the end of the mapping. With the whole
     * space backed, ppu_vm_size 0 also gives the loader's bounds check the
     * one-compare fast path Windows already has.
     *
     * mmap, not calloc: vm_commit() hands vm_base + addr to mprotect, which
     * takes page-aligned addresses only. glibc serves an allocation this big
     * from its own mmap chunk and returns a pointer 16 bytes past the page
     * start, so every commit failed with EINVAL and sys_memory_allocate
     * answered ENOMEM to every call. And 4 GB aligned, not merely page
     * aligned: the HLE recovers guest addresses by truncating host pointers
     * to 32 bits, as vm_init() guarantees for the toolkit's own arena (see
     * guest_arena.h). */
    vm_base = guest_arena_map(VM_SIZE);
    ppu_vm_size = 0;              /* the whole space is backed; no OOB guard needed */
    if (vm_base && ((uintptr_t)vm_base & 0xFFFFFFFFu)) {
        fprintf(stderr, "guest arena at %p is not 4 GB aligned\n", (void*)vm_base);
        guest_arena_unmap(vm_base, VM_SIZE);
        vm_base = nullptr;
    }
#endif
    return vm_base != nullptr;
}

/* ---------------------------------------------------------------------------
 * Main
 * -----------------------------------------------------------------------*/
static void harness_guest_caller(uint32_t opd, uint64_t a0, uint64_t a1,
                                 uint64_t a2, uint64_t a3, uint64_t a4,
                                 uint64_t a5, uint64_t a6, uint64_t a7)
{
    ppu_guest_call(opd, a0, a1, a2, a3, a4, a5, a6, a7);
}

/* ---------------------------------------------------------------------------
 * Running the guest
 * -----------------------------------------------------------------------*/
#if defined(__APPLE__)
/* AppKit only runs on the process's main thread. The Metal backend creates
 * its window and pumps its events with dispatch_sync onto the main queue
 * when it is called from any other thread, as it is from the frame clock.
 * With the guest on the main thread nothing ever serviced that queue: the
 * frame clock blocked in its first rsx_backend_init, no vblank or flip was
 * ever delivered and the FIFO never drained. A title that waits for a flip
 * hangs there. So the guest runs on a thread of its own, with the same
 * 256 MB host stack every guest thread gets (sys_ppu_thread.c), and the
 * main thread turns the run loop until ppu_run returns. Headless runs never
 * touch the main queue, which is why CI does not see the difference. */
struct guest_run { uint32_t entry, stack_top; int rc; volatile int done; };

static void* guest_thread(void* arg)
{
    guest_run* g = (guest_run*)arg;
    g->rc = ppu_run(g->entry, g->stack_top);
    __atomic_store_n(&g->done, 1, __ATOMIC_RELEASE);
    CFRunLoopStop(CFRunLoopGetMain());
    return nullptr;
}

static int run_guest(uint32_t entry, uint32_t stack_top)
{
    static guest_run g;
    g.entry = entry; g.stack_top = stack_top; g.rc = 0; g.done = 0;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u * 1024u);
    pthread_t th;
    int err = pthread_create(&th, &attr, guest_thread, &g);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        fprintf(stderr, "[boot] could not start the guest thread (%d)\n", err);
        return -1;
    }
    /* Short slices: CFRunLoopStop only ends a run that is already going. */
    while (!__atomic_load_n(&g.done, __ATOMIC_ACQUIRE))
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    pthread_join(th, nullptr);
    return g.rc;
}
#elif defined(__ANDROID__) || defined(__linux__)
/* Linux/Android: the frame clock owns the calling thread (SDL3's window and
 * event pump live there), and the guest runs on a 256 MB thread like every
 * other guest thread. A return from ppu_run ends the process explicitly. */
static uint32_t s_guest_entry;
static void* guest_thread_main(void*)
{
#if defined(__ANDROID__)
    dcps3_android_perf_register_thread("guest-main");
#endif
    int rc = ppu_run(s_guest_entry, STACK_TOP);
    printf("\n[boot] ppu_run returned %d (entry function unwound)\n", rc);
    fflush(stdout);
    exit(g_sys_process_exit_called ? (int)g_sys_process_exit_code : 0);
}
static int run_guest(uint32_t entry, uint32_t stack_top)
{
    s_guest_entry = entry;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u * 1024u);
    pthread_t th;
    int err = pthread_create(&th, &attr, guest_thread_main, nullptr);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        fprintf(stderr, "[boot] could not start the guest thread (%d)\n", err);
        return -1;
    }
    frame_clock(NULL);           /* owns SDL3's window until the process exits */
    return 0;
}
#else
static int run_guest(uint32_t entry, uint32_t stack_top) { return ppu_run(entry, stack_top); }
#endif

/* Registered with atexit when an extension has a stop callback; the flag keeps
 * it to one call even if exit is reached twice. */
static void port_extension_stop_once(void)
{
    static std::atomic<bool> stopped{false};
    if (stopped.exchange(true)) return;
    if (auto stop = port_extension()->stop) stop();
}

#ifdef __ANDROID__
/* SDLActivity enters libmain.so through SDL_main. ps3_android.cpp prepares the
 * internal-storage root, log pipe, environment and argv. */
extern "C" int SDL_main(int argc, char** argv);
void ps3_android_setup(int* argc, char*** argv);
#define main SDL_main
#endif

int main(int argc, char** argv)
{
#ifdef __ANDROID__
    ps3_android_setup(&argc, &argv);
#endif
    if (argc < 2) {
        printf("usage: %s <PPU ELF>\n", argv[0]);
        return 2;
    }

#ifdef _WIN32
#pragma comment(lib, "winmm.lib")
    /* 1 ms timer resolution. The default granularity is about 15.6 ms, which
     * inflates every shorter wait the title makes and throttles the whole
     * thing. POSIX timers are already fine-grained. */
    timeBeginPeriod(1);
    setvbuf(stdout, NULL, _IONBF, 0);   /* unbuffered: do not lose prints on a kill */
#endif

    printf("=== ps3recomp game runner ===\n");

    /* Build extensions (port_extension.h): null unless one is registered. */
    if (auto prepare = port_extension()->prepare) prepare(argv[1]);

    if (!alloc_guest_vm()) {
        fprintf(stderr, "ERROR: could not allocate the guest address space\n");
        return 1;
    }
    dcps3_spu_jit_install();

    uint32_t entry = ppu_load_elf(argv[1]);
    if (!entry) {
        fprintf(stderr, "ERROR: could not load %s\n", argv[1]);
        return 1;
    }
    if (const char* js = getenv("DCP3_JIT_SELFTEST"); js && *js && strcmp(js, "0") != 0) {
        char jit_err[192];
        if (!dcps3_ppu_jit_supported()) {
            fprintf(stderr, "[ppu-jit-selftest] SKIP (not AArch64)\n");
        } else if (dcps3_ppu_jit_selftest(jit_err, sizeof jit_err)) {
            fprintf(stderr, "[ppu-jit-selftest] PASS\n");
        } else {
            fprintf(stderr, "[ppu-jit-selftest] FAIL: %s\n", jit_err);
        }
        fflush(stderr);
    }

    derive_vfs_root(argv[1]);
    printf("[boot] VFS root: %s\n", ppu_vfs_root);
    {
        static const char* const cand[] = { "/PS3_GAME/PARAM.SFO", "/game/PARAM.SFO" };
        char sfo[1024];
        for (unsigned i = 0; i < sizeof cand / sizeof cand[0]; i++) {
            snprintf(sfo, sizeof sfo, "%s%s", ppu_vfs_root, cand[i]);
            FILE* f = fopen(sfo, "rb");
            if (!f) continue;
            fclose(f);
            cellGame_init_from_paramsfo(sfo);
            printf("[boot] PARAM.SFO: %s\n", sfo);
            break;
        }
    }

    if (!dcps3_ppu_interp_install(argv[1], entry)) {
        fprintf(stderr, "ERROR: could not initialize PPU runtime\n");
        return 1;
    }
    ppu_hle_init();          /* firmware import NID -> HLE handlers */
    ppu_sysprx_register();   /* boot-critical CRT */
    ppu_fs_register();       /* cellFs over the game directory */
    lv2_init_syscalls();     /* the lv2 syscall table */

    /* Install the guest-callback hook, then start the frame clock. It no-ops
     * until the title registers its vblank and flip handlers during init. */
    g_ps3_guest_caller = harness_guest_caller;
    if (auto start = port_extension()->start) start(argv[1]);
    /* stop runs once at process exit, whichever path ends the run. */
    if (port_extension()->stop) std::atexit(port_extension_stop_once);
#if !defined(__ANDROID__) && !defined(__linux__)
    CreateThread(NULL, 4u * 1024 * 1024, frame_clock, NULL, 0, NULL);
#endif

    printf("\n[boot] dispatching entry OPD 0x%08X (stack top 0x%08X)\n\n",
           entry, STACK_TOP);

    /* A title that reads its own stack bounds (to find data its parent left
     * below the top, say) gets the stack it really runs on. */
    g_ppu_main_stack_addr = STACK_TOP - STACK_SIZE;
    g_ppu_main_stack_size = STACK_SIZE;

    int rc = run_guest(entry, STACK_TOP);
    printf("\n[boot] ppu_run returned %d (entry function unwound)\n", rc);

    /* A title that called sys_process_exit never reaches this line: that path
     * ends in the host exit(). Getting here means the entry function returned
     * instead, so hand back the status the guest published if it published
     * one. Returning a hardcoded 0 would report success for a run that never
     * got anywhere. */
    return g_sys_process_exit_called ? (int)g_sys_process_exit_code : 0;
}
