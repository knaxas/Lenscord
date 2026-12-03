#ifndef LENSCORD_PLUGIN_H
#define LENSCORD_PLUGIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LC_API_VERSION 2

#if defined(_WIN32)
#define LC_EXPORT __declspec(dllexport)
#else
#define LC_EXPORT __attribute__((visibility("default")))
#endif

typedef struct LcFrame {
    int32_t width;
    int32_t height;
    uint8_t* y;
    int32_t y_stride;
    uint8_t* uv;
    int32_t uv_stride;
    int64_t timestamp_us;
} LcFrame;

typedef enum LcParamType {
    LC_PARAM_BOOL = 0,
    LC_PARAM_FLOAT = 1,
    LC_PARAM_INT = 2,
    LC_PARAM_CHOICE = 3,
    LC_PARAM_FILE = 4,
    LC_PARAM_LINK = 5
} LcParamType;

typedef struct LcParam {
    const char* id;
    const char* label;
    const char* description;
    LcParamType type;
    float min_value;
    float max_value;
    float default_value;
    const char* format;
    const char* const* choices;
    int32_t choice_count;
} LcParam;

typedef enum LcLogLevel { LC_LOG_INFO = 0, LC_LOG_WARNING = 1, LC_LOG_ERROR = 2 } LcLogLevel;

typedef struct LcHost {
    uint32_t api_version;
    const char* plugin_dir;
    void* host_context;
    void (*log)(void* host_context, LcLogLevel level, const char* message);
} LcHost;

typedef struct LcPluginApi {
    uint32_t api_version;
    const LcParam* params;
    int32_t param_count;
    void* (*create)(const LcHost* host);
    void (*destroy)(void* instance);
    void (*set_param)(void* instance, const char* id, float value);
    int32_t (*process)(void* instance, LcFrame* frame);
    const char* (*status)(void* instance);
    void (*set_text)(void* instance, const char* id, const char* value);
    int32_t (*source_size)(void* instance, int32_t* width, int32_t* height);
    int32_t (*source_read)(void* instance, LcFrame* frame);
    const char* (*get_text)(void* instance, const char* id);
} LcPluginApi;

LC_EXPORT const LcPluginApi* lenscord_plugin_get_api(void);

#ifdef __cplusplus
}
#endif

#endif
