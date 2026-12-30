/*
 * Android setup for Dragon's Crown (PS3): prepares the app's internal storage,
 * stdio -> logcat + boot-last.log, environment defaults and argv for main().
 * The layout mirrors the Linux development run: <root>/disc/PS3_GAME holds the
 * owner's extracted game data and EBOOT.ELF; <root>/vfs is PS3_VFS_ROOT.
 */
#ifdef __ANDROID__
#include "ps3_touch.h"
#include "guest_image.h"
#include "ppu_interp.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>
#include <android/log.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <jni.h>
#include <string>

static std::string s_root;
static FILE* s_logf = nullptr;
static int s_log_pipe[2] = { -1, -1 };

static void* log_pump(void*)
{
    char buf[4096];
    std::string line;
    for (;;) {
        const ssize_t n = read(s_log_pipe[0], buf, sizeof buf);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        if (s_logf) { fwrite(buf, 1, (size_t)n, s_logf); fflush(s_logf); }
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] == '\n') {
                __android_log_write(ANDROID_LOG_INFO, "DCP3", line.c_str());
                line.clear();
            } else if (line.size() < 2000) {
                line.push_back(buf[i]);
            }
        }
    }
    return nullptr;
}

static void log_start(void)
{
    const std::string dir = s_root + "/log";
    mkdir(dir.c_str(), 0755);
    rename((dir + "/boot-last.log").c_str(), (dir + "/boot-prev.log").c_str());
    s_logf = fopen((dir + "/boot-last.log").c_str(), "w");
    if (pipe(s_log_pipe) != 0) return;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    dup2(s_log_pipe[1], STDOUT_FILENO);
    dup2(s_log_pipe[1], STDERR_FILENO);
    pthread_t th;
    pthread_create(&th, nullptr, log_pump, nullptr);
    pthread_detach(th);
}

static void mkdirs(const std::string& path)
{
    std::string cur;
    size_t i = 0;
    while (i <= path.size()) {
        const size_t j = path.find('/', i);
        cur = path.substr(0, j == std::string::npos ? path.size() : j);
        if (!cur.empty() && cur != "/") mkdir(cur.c_str(), 0755);
        if (j == std::string::npos) break;
        i = j + 1;
    }
}

static bool exists(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

static void link_to(const std::string& target, const std::string& link)
{
    const size_t slash = link.rfind('/');
    if (slash != std::string::npos) mkdirs(link.substr(0, slash));
    char cur[4096];
    const ssize_t n = readlink(link.c_str(), cur, sizeof cur - 1);
    if (n >= 0) {
        cur[n] = 0;
        if (target == cur) return;
    }
    unlink(link.c_str());
    if (symlink(target.c_str(), link.c_str()) != 0)
        fprintf(stderr, "[android] symlink %s -> %s failed: %s\n", link.c_str(), target.c_str(),
                strerror(errno));
}

static void set_default(const char* name, const std::string& value)
{
    setenv(name, value.c_str(), 0);
}

static void read_env_file(const char* name)
{
    FILE* f = fopen((s_root + "/" + name).c_str(), "r");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || !*p) continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char* v = eq + 1;
        size_t len = strlen(v);
        while (len && (v[len - 1] == '\n' || v[len - 1] == '\r')) v[--len] = 0;
        setenv(p, v, 1);
        printf("[android] %s: %s=%s\n", name, p, v);
    }
    fclose(f);
}

extern "C" int dc_isofs_mount(int fd, const char* prefix);

static int java_iso_fd(void)
{
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (!env || !act) return -1;
    jclass c = env->GetObjectClass(act);
    int fd = -1;
    if (c) {
        jmethodID m = env->GetStaticMethodID(c, "getIsoFd", "()I");
        if (m) {
            fd = env->CallStaticIntMethod(c, m);
            if (env->ExceptionCheck()) { env->ExceptionDescribe(); env->ExceptionClear(); fd = -1; }
        } else {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(c);
    }
    env->DeleteLocalRef(act);
    return fd;
}

static std::string java_gpu_driver(void)
{
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    std::string id;
    if (!env || !act) return id;
    jclass c = env->GetObjectClass(act);
    if (c) {
        jmethodID m = env->GetMethodID(c, "getGpuDriver", "()Ljava/lang/String;");
        if (m) {
            jstring s = (jstring)env->CallObjectMethod(act, m);
            if (env->ExceptionCheck()) {
                env->ExceptionDescribe();
                env->ExceptionClear();
            } else if (s) {
                const char* utf = env->GetStringUTFChars(s, nullptr);
                if (utf) { id = utf; env->ReleaseStringUTFChars(s, utf); }
                env->DeleteLocalRef(s);
            }
        } else {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(c);
    } else {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(act);
    return id;
}

static const char* const kTitleId = "BLUS30767";

static void make_vfs(void)
{
    const std::string disc = s_root + "/disc";
    const std::string vfs  = s_root + "/vfs";
    mkdirs(vfs);
    if (exists(disc + "/PS3_GAME")) link_to(disc + "/PS3_GAME", vfs + "/PS3_GAME");
    if (exists(disc + "/PS3_UPDATE")) link_to(disc + "/PS3_UPDATE", vfs + "/PS3_UPDATE");
    /* /dev_hdd0/game/BLUS30767: writable dir, USRDIR from the disc if present. */
    mkdirs(vfs + "/game/" + kTitleId);
    if (exists(disc + "/PS3_GAME/USRDIR"))
        link_to(disc + "/PS3_GAME/USRDIR", vfs + "/game/" + kTitleId + "/USRDIR");
    mkdirs(vfs + "/dev_hdd0/home/00000001/savedata");
    mkdirs(vfs + "/dev_hdd1/cache");
}

void ps3_android_setup(int* argc, char*** argv)
{
    const char* internal = SDL_GetAndroidInternalStoragePath();
    s_root = internal ? internal : "/data/local/tmp/dcps3";
    if (const char* r = getenv("DCP3_ROOT"); r && *r) s_root = r;
    mkdirs(s_root);
    log_start();
    printf("[android] root %s\n", s_root.c_str());

    /* UI settings first; a hand-written env.txt is the explicit override. */
    read_env_file("settings.env");
    read_env_file("env.txt");
    /* The app's GPU Driver screen writes SharedPreferences; env.txt, if it
     * names RSX_VULKAN_DRIVER, stays the explicit override. */
    if (!getenv("RSX_VULKAN_DRIVER")) {
        const std::string driver = java_gpu_driver();
        if (!driver.empty()) {
            setenv("RSX_VULKAN_DRIVER", driver.c_str(), 1);
            printf("[android] gpu driver: %s\n", driver.c_str());
        }
    }
    if (const char* d = getenv("RSX_VULKAN_DRIVER"); d && *d) {
        printf("[android] custom GPU driver selected: %s\n", d);
    }
    const std::string r = s_root;
    mkdirs(r + "/disc");
    mkdirs(r + "/cache/spirv");
    mkdirs(r + "/gamedata");
    mkdirs(r + "/vfs");
    mkdirs(r + "/vfs/game");
    mkdirs(r + "/hdd0/game");
    mkdirs(r + "/hdd0/home/00000001/savedata");
    mkdirs(r + "/hdd0/dev_hdd1/cache");

    /* Preferred: mount the player's ISO directly via the SAF descriptor the
     * activity opened. Only PS3_GAME and PS3_DISC.SFB are served from the ISO;
     * VFS paths under game/, dev_hdd0/ stay writable internal storage. */
    int iso_fd = java_iso_fd();
    bool iso_mounted = false;
    if (iso_fd >= 0) {
        /* Real placeholders so the VFS root listing shows the disc entries. */
        mkdir((r + "/vfs/PS3_GAME").c_str(), 0755);
        FILE* ph = fopen((r + "/vfs/PS3_DISC.SFB").c_str(), "wb");
        if (ph) fclose(ph);
        if (dc_isofs_mount(iso_fd, (r + "/vfs").c_str()) == 0) {
            iso_mounted = true;
            printf("[android] ISO mounted at %s/vfs (fd %d)\n", r.c_str(), iso_fd);
        } else {
            close(iso_fd);
        }
    }
    if (!iso_mounted) make_vfs();

    set_default("PS3_VFS_ROOT", r + "/vfs");
    if (iso_mounted) {
        /* /dev_hdd0 must not land under the read-only ISO mount. */
        set_default("PS3_HDD0_ROOT", r + "/hdd0");
        set_default("PS3_HDD1_ROOT", r + "/hdd0/dev_hdd1");
    } else {
        set_default("PS3_HDD1_ROOT", r + "/vfs/dev_hdd1");
    }
    set_default("PS3_GAMEDATA_ROOT", r + "/gamedata");
    set_default("PS3RECOMP_SPIRV_CACHE", r + "/cache/spirv");
    set_default("PS3_TITLE", "Dragon's Crown");
    set_default("PS3_LANG", "en");
    set_default("PS3RECOMP_VK_GUEST_PROGRAMS", "1");
    set_default("PS3RECOMP_FULLSCREEN", "1");
    set_default("RSX_FULLSCREEN", "1");
    set_default("SPU_FLOAT_RZ", "1");
    set_default("PAD_NO_KEYBOARD", "1");
    set_default("PS3_VERBOSE", "0");   /* per-job/per-wait logs are huge on a pipe */
    /* Profiling adds atomics per JIT block and slow op; keep it opt-in via
     * env.txt when diagnosing performance rather than paying for it in play. */
    set_default("DCP3_PPU_PROF", "0");
    set_default("AUDIO_STATUS", "1");
    /* One guest block per 5.33 ms on the monotonic clock. Queue-only pacing
     * mixes in bursts when the device pulls several blocks at once, which
     * can consume Dragon's Crown's ring while its writer is between calls
     * and make the title's ring writer fall behind by a whole cycle. */
    set_default("AUDIO_PACE", "clock");
    /* Boot diagnostics (PPU_WAITPROF, SPURS_JOB_STATS, FIBER_DUMP, WATCHDOG)
     * stay unset by default now that boot is clean; env.txt can enable them. */

    ps3_touch_register();

    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");

    static std::string eboot = r + "/EBOOT.ELF";   /* imported by SetupActivity */
    if (const char* e = getenv("DCP3_EBOOT"); e && *e) eboot = e;
    if (!exists(eboot))
        fprintf(stderr, "[android] %s is missing (select EBOOT.ELF in Setup)\n",
                eboot.c_str());
    else
        dcps3_guest_image_inspect(eboot.c_str());
    {
        char ppu_err[192];
        if (ppu_interp_selftest(ppu_err, sizeof ppu_err))
            fprintf(stderr, "[ppu-selftest] PASS\n");
        else
            fprintf(stderr, "[ppu-selftest] FAIL: %s\n", ppu_err);
    }
    static char arg0[] = "DragonCrownPs3";
    static char* av[3] = { arg0, (char*)eboot.c_str(), nullptr };
    *argc = 2;
    *argv = av;
}

/* Hooks the toolkit's Vulkan engine refers to on Android. Custom drivers are
 * loaded through the linked libadrenotools from <root>/drivers/<id>; its hook
 * libraries sit beside libmain.so in the app's native library folder. */
extern "C" const char* dod3_linux_data_dir(void) { return s_root.c_str(); }

extern "C" const char* dod3_android_native_lib_dir(void)
{
    static std::string dir;
    if (!dir.empty()) return dir.c_str();
    JNIEnv* env = (JNIEnv*)SDL_GetAndroidJNIEnv();
    jobject act = (jobject)SDL_GetAndroidActivity();
    if (env && act) {
        if (env->PushLocalFrame(16) == 0) {
            jclass ac = env->GetObjectClass(act);
            if (env->ExceptionCheck()) { env->ExceptionClear(); ac = nullptr; }
            jmethodID ai_m = ac ? env->GetMethodID(ac, "getApplicationInfo",
                                                   "()Landroid/content/pm/ApplicationInfo;") : nullptr;
            if (env->ExceptionCheck()) { env->ExceptionClear(); ai_m = nullptr; }
            jobject ai = ai_m ? env->CallObjectMethod(act, ai_m) : nullptr;
            if (env->ExceptionCheck()) { env->ExceptionClear(); ai = nullptr; }
            jclass aic = env->FindClass("android/content/pm/ApplicationInfo");
            if (env->ExceptionCheck()) { env->ExceptionClear(); aic = nullptr; }
            jfieldID f = (aic && ai) ? env->GetFieldID(aic, "nativeLibraryDir", "Ljava/lang/String;") : nullptr;
            if (env->ExceptionCheck()) { env->ExceptionClear(); f = nullptr; }
            if (f) {
                jstring s = (jstring)env->GetObjectField(ai, f);
                if (env->ExceptionCheck()) {
                    env->ExceptionClear();
                } else if (s) {
                    if (const char* utf = env->GetStringUTFChars(s, nullptr)) {
                        dir = utf;
                        env->ReleaseStringUTFChars(s, utf);
                    }
                    env->DeleteLocalRef(s);
                }
            }
            if (aic) env->DeleteLocalRef(aic);
            if (ai) env->DeleteLocalRef(ai);
            if (ac) env->DeleteLocalRef(ac);
            env->PopLocalFrame(nullptr);
        } else {
            env->ExceptionClear();
        }
        env->DeleteLocalRef(act);
    }
    if (dir.empty()) {
        /* Fallback: folder of the libmain.so mapping. */
        if (FILE* f = fopen("/proc/self/maps", "rb")) {
            char line[4096];
            while (fgets(line, sizeof line, f)) {
                char* p = strstr(line, "libmain.so");
                if (!p) continue;
                char* start = p;
                while (start > line && start[-1] != ' ' && start[-1] != '\t') start--;
                char* end = strrchr(start, '/');
                if (end && end > start) {
                    dir.assign(start, (size_t)(end - start));
                    break;
                }
            }
            fclose(f);
        }
    }
    return dir.c_str();
}
/* Safe-mode boot guard markers, read by DriverStore.checkBoot on the home
 * screen. Written only when a custom driver was selected; a boot that never
 * presents a guest frame leaves no marker and is treated as failed. */
static void driver_marker(const char* name)
{
    const char* id = getenv("RSX_VULKAN_DRIVER");
    if (!id || !*id) return;
    FILE* f = fopen((s_root + "/" + name).c_str(), "w");
    if (!f) return;
    fprintf(f, "%s\n", id);
    fclose(f);
}

extern "C" void ps3_android_driver_boot_ok(void)
{
    static bool wrote = false;
    if (wrote) return;
    wrote = true;
    driver_marker(".driver-boot-ok");
}

extern "C" void ps3_android_driver_boot_failed(void)
{
    driver_marker(".driver-boot-failed");
}

extern "C" int dod3_android_sgsr2_supported(void) { return 0; }
#endif
