#pragma once
// Narrow boot contract fake; the real scheduler/task implementation is covered
// by the ESP-IDF runtime fixture, not substituted into firmware builds.
using esp_err_t = int;
inline constexpr esp_err_t ESP_OK = 0;
namespace espos::cron {
class Scheduler final {
public:
    static Scheduler& instance() { static Scheduler value; return value; }
    esp_err_t start() { ++requests; if (result == ESP_OK) created = true; return result; }
    unsigned requests = 0;
    bool created = false;
    esp_err_t result = ESP_OK;
};
}
