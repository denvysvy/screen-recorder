#pragma once
#include <stdint.h>
#ifndef _WIN32
#define API
#elif defined(ENGINE_BUILD)
#define API __declspec(dllexport)
#else
#define API __declspec(dllimport)
#endif
#ifdef __cplusplus
extern "C" {
#endif
typedef struct RecorderStats {
    int64_t captured, encoded, dropped, duplicated, coalesced, elapsed_us;
    char encoder[64];
} RecorderStats;
// Odd crop sizes lose one pixel at the right/bottom. Scaled output must be even.
// Single session. Serialize calls. UTF-8 output path. Zero means success.
API int recorder_start(const char* path, int x, int y, int width, int height, int fps);
// GPU timestamps can be combined with any one mode. V2 is zero.
enum RecorderFlags {
    REC_SERIAL=1, REC_TIMESTAMPS=2, REC_CPU=4, REC_BGRA=8, REC_GPU=16,
    REC_GPU_STRICT=32 // GPU NV12 without the benchmark CPU retry
};
// Pass zero output dimensions to keep the crop size.
API int recorder_start_ex(const char* path, int x, int y, int width, int height, int fps,
                          int flags, int output_width, int output_height);
// Available on the calling thread after stop, until its next start/stop.
API const char* recorder_report(void);
API int recorder_stop(RecorderStats* stats);
API const char* recorder_error(void);
#ifdef __cplusplus
}
#endif
