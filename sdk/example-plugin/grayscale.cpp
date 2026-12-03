#include <algorithm>
#include <cstring>

#include "lenscord_plugin.h"

namespace {

const LcParam kParams[] = {
    {"amount", "Stärke", "Wie stark die Farben entfernt werden.", LC_PARAM_FLOAT, 0, 100, 100, "%.0f %%", nullptr, 0},
};

struct Grayscale {
    float amount = 1.0f;
};

void* Create(const LcHost* host) {
    if (host->log) host->log(host->host_context, LC_LOG_INFO, "Schwarzweiß-Filter gestartet");
    return new Grayscale();
}

void Destroy(void* instance) { delete static_cast<Grayscale*>(instance); }

void SetParam(void* instance, const char* id, float value) {
    if (std::strcmp(id, "amount") == 0) static_cast<Grayscale*>(instance)->amount = value / 100.0f;
}

int32_t Process(void* instance, LcFrame* frame) {
    const float keep = 1.0f - static_cast<Grayscale*>(instance)->amount;
    for (int y = 0; y < frame->height / 2; ++y) {
        uint8_t* row = frame->uv + static_cast<size_t>(y) * frame->uv_stride;
        for (int x = 0; x < frame->width; ++x) row[x] = static_cast<uint8_t>(128 + (row[x] - 128) * keep);
    }
    return 0;
}

const LcPluginApi kApi = {LC_API_VERSION, kParams, 1, &Create, &Destroy, &SetParam, &Process, nullptr};

}

extern "C" LC_EXPORT const LcPluginApi* lenscord_plugin_get_api(void) { return &kApi; }
