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
// Single session. Serialize calls. UTF-8 output path. Zero means success.
API int recorder_start(const char* path, int x, int y, int width, int height, int fps);
API int recorder_stop(RecorderStats* stats);
API const char* recorder_error(void);
#ifdef __cplusplus
}
#endif
