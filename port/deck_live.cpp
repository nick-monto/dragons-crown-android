/*
 * Live state for the second-screen deck (Android): reads the live hero record
 * and the in-memory save slots out of the guest's main RAM.
 *
 * The game keeps its save data and scene hero records in the same big-endian
 * layout as SAVE0.DAT (PS3 plaintext). The hero record is found by its twin
 * 8-byte name fields, class, level and uid at the published offsets; the
 * in-memory save buffer by its "DCSD" header and a matching character record.
 * Both locations are cached and revalidated before a scan is repeated; a missing
 * in-memory save is retried quickly at first, then only once a minute, so the
 * deck thread does not scan all of guest RAM indefinitely.
 */
#ifdef __ANDROID__
#include <jni.h>
#include <mutex>
#include <stdint.h>
#include <string.h>
#include <time.h>

extern uint8_t* vm_base;

namespace {

constexpr uint32_t kScanEnd = 0x10000000u;   // PS3 main RAM (256 MiB)
constexpr uint32_t kSaveSize = 0x20EB18u;
constexpr uint32_t kSlotStride = 0xAF8D4u;
constexpr uint32_t kSlotGold = 0xAF288u;
constexpr uint32_t kCharView = 0xA400u;
constexpr uint32_t kCharStride = 0x21D0u;
constexpr uint32_t kCharName = 0x208u;
constexpr uint32_t kCharUid = 0x1E0u;

constexpr uint32_t kHeroHpCur = 0x0Cu;
constexpr uint32_t kHeroHpMax = 0x10u;
constexpr uint32_t kHeroMpCur = 0x14u;
constexpr uint32_t kHeroMpMax = 0x16u;
constexpr uint32_t kHeroSkillPoints = 0x24u;
constexpr uint32_t kHeroLevel = 0x26u;
constexpr uint32_t kHeroClass = 0x27u;
constexpr uint32_t kHeroStory = 0x6Fu;
constexpr uint32_t kHeroUid = 0x110u;
constexpr uint32_t kHeroName = 0x138u;
constexpr uint32_t kHeroName2 = 0x140u;
constexpr uint32_t kHeroLastStage = 0x21CAu;
constexpr uint32_t kHeroSpan = 0x21D0u;
constexpr uint64_t kRescanStartMs = 1000;
constexpr uint64_t kRescanMaxMs = 5000;
/* Normal play may not keep an in-memory save buffer at all; after a few quick
 * misses, keep checking for one at a low background rate instead of every 5 s. */
constexpr uint64_t kSaveSlowRescanMs = 60000;
constexpr int kSaveFastScans = 5;

constexpr int kOutWords = 11;
constexpr int kOutFlags = 0;
constexpr int kOutHpCur = 1;
constexpr int kOutHpMax = 2;
constexpr int kOutMpCur = 3;
constexpr int kOutMpMax = 4;
constexpr int kOutGold = 5;
constexpr int kOutLevel = 6;
constexpr int kOutSkillPoints = 7;
constexpr int kOutStory = 8;
constexpr int kOutStage = 9;
constexpr int kOutUid = 10;
constexpr int kFlagHero = 1;
constexpr int kFlagGold = 2;

std::mutex g_lock;
uint8_t g_pattern[8];
bool g_have_target = false;
uint32_t g_uid = 0;
int g_class = -1;
int g_version = 0;
uint32_t g_hero_ea = 0;
uint32_t g_save_ea = 0;
uint64_t g_hero_scan_ms = 0;
uint64_t g_hero_rescan_ms = kRescanStartMs;
uint64_t g_save_scan_ms = 0;
uint64_t g_save_rescan_ms = kRescanStartMs;
int g_save_scans = 0;

uint64_t now_ms()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

inline uint16_t read16(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

inline uint32_t read32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

bool hero_at(const uint8_t* vm, uint32_t ea)
{
    if (ea > kScanEnd - kHeroSpan || (ea & 3u) || !vm) return false;
    if (memcmp(vm + ea + kHeroName, g_pattern, 8) != 0 ||
        memcmp(vm + ea + kHeroName2, g_pattern, 8) != 0) {
        return false;
    }
    if (read32(vm + ea + kHeroUid) != g_uid) return false;
    if (g_class >= 0 && g_class < 6 && vm[ea + kHeroClass] != (uint8_t)g_class) return false;
    if (vm[ea + kHeroLevel] > 250) return false;
    const uint16_t hp_max = read16(vm + ea + kHeroHpMax);
    const uint16_t hp_cur = read16(vm + ea + kHeroHpCur);
    return hp_max > 0 && hp_cur <= hp_max;
}

uint32_t find_hero(const uint8_t* vm)
{
    uint64_t pattern = 0;
    memcpy(&pattern, g_pattern, sizeof pattern);
    uint32_t first = 0;
    const uint32_t end = kScanEnd - kHeroName2 - 8;
    /* Hero records are 4-byte aligned, so walking 8 bytes at a time checks
     * both candidate alignments without a per-byte library call. */
    for (uint32_t base = kHeroName; base <= end; base += 8) {
        uint64_t a, b;
        memcpy(&a, vm + base, 8);
        memcpy(&b, vm + base + 8, 8);
        if (a == pattern && b == pattern) {
            const uint32_t ea = base - kHeroName;
            if (hero_at(vm, ea)) {
                if (!first) first = ea;
                if (g_save_ea && (ea < g_save_ea || ea >= g_save_ea + kSaveSize)) {
                    return ea;
                }
            }
        }
        if (base + 4 <= end) {
            const uint64_t ab = (a >> 32) | (b << 32);
            if (ab == pattern) {
                uint64_t c;
                memcpy(&c, vm + base + 12, 8);
                if (c == pattern) {
                    const uint32_t ea = base + 4 - kHeroName;
                    if (hero_at(vm, ea)) {
                        if (!first) first = ea;
                        if (g_save_ea && (ea < g_save_ea || ea >= g_save_ea + kSaveSize)) {
                            return ea;
                        }
                    }
                }
            }
        }
    }
    return first;
}

bool save_at(const uint8_t* vm, uint32_t ea, uint32_t* gold)
{
    if (ea > kScanEnd - kSaveSize || (ea & 3u) || !vm) return false;
    if (memcmp(vm + ea + 4, "DCSD", 4) != 0) return false;
    const uint32_t version = read32(vm + ea + 8);
    if (version != 36 && version != 38) return false;
    for (uint32_t slot = 0; slot < 3; slot++) {
        const uint32_t slot_base = ea + slot * kSlotStride;
        for (uint32_t i = 0; i < 16; i++) {
            const uint32_t view = slot_base + kCharView + i * kCharStride;
            if (memcmp(vm + view + kCharName, g_pattern, 8) != 0) continue;
            if (read32(vm + view + kCharUid) != g_uid) continue;
            const uint32_t value = read32(vm + slot_base + kSlotGold);
            if (value > 99999999u) continue;
            if (gold) *gold = value;
            return true;
        }
    }
    return false;
}

uint32_t find_save(const uint8_t* vm, uint32_t* gold)
{
    uint32_t magic = 0;
    memcpy(&magic, "DCSD", 4);
    const uint32_t last_pos = kScanEnd - kSaveSize + 4;
    for (uint32_t base = 0; base <= last_pos; base += 8) {
        uint64_t word = 0;
        memcpy(&word, vm + base, 8);
        const uint32_t lo = (uint32_t)word;
        const uint32_t hi = (uint32_t)(word >> 32);
        if (lo == magic && base >= 4) {
            const uint32_t ea = base - 4;
            if (save_at(vm, ea, gold)) return ea;
        }
        if (base + 4 <= last_pos && hi == magic) {
            const uint32_t ea = base;
            if (save_at(vm, ea, gold)) return ea;
        }
    }
    return 0;
}

void configure_impl(const char* name, uint32_t uid, int class_id, int version)
{
    std::lock_guard<std::mutex> guard(g_lock);
    g_have_target = false;
    g_uid = uid;
    g_class = class_id;
    g_version = version;
    g_hero_ea = 0;
    g_save_ea = 0;
    g_hero_scan_ms = 0;
    g_hero_rescan_ms = kRescanStartMs;
    g_save_scan_ms = 0;
    g_save_rescan_ms = kRescanStartMs;
    g_save_scans = 0;
    memset(g_pattern, 0, sizeof g_pattern);
    if (!name || !*name) return;
    const size_t len = strlen(name);
    memcpy(g_pattern, name, len < 8 ? len : 8);
    g_have_target = true;
}

void snapshot_impl(int32_t out[kOutWords])
{
    memset(out, 0, sizeof(int32_t) * kOutWords);
    std::lock_guard<std::mutex> guard(g_lock);
    const uint8_t* vm = vm_base;
    if (!g_have_target || !vm) return;
    uint32_t gold = 0;
    if (g_save_ea && !save_at(vm, g_save_ea, &gold)) g_save_ea = 0;
    if (g_hero_ea && !hero_at(vm, g_hero_ea)) g_hero_ea = 0;
    const uint64_t now = now_ms();
    if (!g_hero_ea && now - g_hero_scan_ms >= g_hero_rescan_ms) {
        g_hero_scan_ms = now;
        g_hero_ea = find_hero(vm);
        if (g_hero_ea) {
            g_hero_rescan_ms = kRescanStartMs;
        } else if (g_hero_rescan_ms < kRescanMaxMs) {
            g_hero_rescan_ms *= 2;
            if (g_hero_rescan_ms > kRescanMaxMs) g_hero_rescan_ms = kRescanMaxMs;
        }
    }
    if (!g_save_ea && now - g_save_scan_ms >= g_save_rescan_ms) {
        g_save_scan_ms = now;
        g_save_scans++;
        g_save_ea = find_save(vm, &gold);
        if (g_save_ea) {
            g_save_rescan_ms = kRescanStartMs;
            g_save_scans = 0;
        } else if (g_save_scans < kSaveFastScans) {
            if (g_save_rescan_ms < kRescanMaxMs) {
                g_save_rescan_ms *= 2;
                if (g_save_rescan_ms > kRescanMaxMs) g_save_rescan_ms = kRescanMaxMs;
            }
        } else {
            g_save_rescan_ms = kSaveSlowRescanMs;
        }
    }
    if (g_save_ea) {
        out[kOutFlags] |= kFlagGold;
        out[kOutGold] = (int32_t)gold;
    }
    if (g_hero_ea) {
        const uint8_t* hero = vm + g_hero_ea;
        out[kOutFlags] |= kFlagHero;
        out[kOutHpCur] = read16(hero + kHeroHpCur);
        out[kOutHpMax] = read16(hero + kHeroHpMax);
        out[kOutMpCur] = read16(hero + kHeroMpCur);
        out[kOutMpMax] = read16(hero + kHeroMpMax);
        out[kOutLevel] = hero[kHeroLevel] + 1;
        out[kOutSkillPoints] = read16(hero + kHeroSkillPoints);
        out[kOutStory] = hero[kHeroStory];
        out[kOutUid] = (int32_t)g_uid;
        int stage = -1;
        if (g_version == 38) {
            const uint16_t raw = read16(hero + kHeroLastStage);
            if (raw != 0xFFFF) stage = raw;
        }
        out[kOutStage] = stage;
    }
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_io_github_dragonscrownps3_DeckLive_configure(JNIEnv* env, jclass, jstring name,
                                                   jint uid, jint class_id, jint version)
{
    if (!env) {
        configure_impl(nullptr, (uint32_t)uid, class_id, version);
        return;
    }
    if (!name) {
        configure_impl(nullptr, (uint32_t)uid, class_id, version);
        return;
    }
    const char* utf = env->GetStringUTFChars(name, nullptr);
    configure_impl(utf, (uint32_t)uid, class_id, version);
    if (utf) env->ReleaseStringUTFChars(name, utf);
}

extern "C" JNIEXPORT jintArray JNICALL
Java_io_github_dragonscrownps3_DeckLive_snapshot(JNIEnv* env, jclass)
{
    int32_t out[kOutWords];
    snapshot_impl(out);
    if (!env) return nullptr;
    jintArray result = env->NewIntArray(kOutWords);
    if (!result) return nullptr;
    env->SetIntArrayRegion(result, 0, kOutWords, (const jint*)out);
    return result;
}
#endif
