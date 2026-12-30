/* Android-only scheduling, ADPF and Adreno Turbo helpers for the native
 * runtime. No-ops on other hosts. */
#ifndef DCP3_ANDROID_PERF_H
#define DCP3_ANDROID_PERF_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void dcps3_android_perf_register_thread(const char* role);
void dcps3_android_perf_set_target_ns(int64_t ns);
void dcps3_android_perf_start(void);
void dcps3_android_perf_frame(void);
void dcps3_android_perf_tick(void);
void dcps3_android_perf_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif
