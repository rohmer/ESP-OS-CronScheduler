#pragma once
// Expose the real production SDK hook body as a normal native function.
#define ESP_SYSTEM_INIT_FN(name, stage, cores, priority) esp_err_t name()
