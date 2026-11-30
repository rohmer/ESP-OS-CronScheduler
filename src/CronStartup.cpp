#include "espos/CronScheduler.h"
#include "esp_private/startup_internal.h"

#if CONFIG_ESPOS_CRON_AUTOSTART
#if defined(__GNUC__)
extern "C" bool espos_startup_uses_aspect() noexcept __attribute__((weak));
#else
// The ESP-IDF port uses GNU weak imports. Native non-ELF contract ports
// provide an explicit marker stub when compiling this SDK registration.
extern "C" bool espos_startup_uses_aspect() noexcept;
#endif

// ESPOS_ASPECT_STARTUP v1
// Built-in Minimal/Full apps defer creation to Aspect's cron action after SDK
// readiness. Older/custom apps retain the pre-FreeRTOS core-0 initializer.
ESP_SYSTEM_INIT_FN(espos_cron_boot, SECONDARY, BIT(0), 240) {
#if defined(__GNUC__)
    if (espos_startup_uses_aspect && espos_startup_uses_aspect()) return ESP_OK;
#else
    if (espos_startup_uses_aspect()) return ESP_OK;
#endif
    return espos::cron::Scheduler::instance().start();
}
#endif
