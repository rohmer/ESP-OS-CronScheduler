#include "espos/CronScheduler.h"
#include <cstdio>
#include <cstdlib>

#define CHECK(value) do { if (!(value)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #value); std::abort(); } } while (false)
extern "C" bool espos_startup_uses_aspect() noexcept { return TEST_ASPECT_MANAGED != 0; }
#if CONFIG_ESPOS_CRON_AUTOSTART
esp_err_t espos_cron_boot();
#endif

int main()
{
    auto& service = espos::cron::Scheduler::instance();
    CHECK(service.requests == 0 && !service.created);
#if CONFIG_ESPOS_CRON_AUTOSTART
    service.result = -77;
#if TEST_ASPECT_MANAGED
    CHECK(espos_cron_boot() == ESP_OK && service.requests == 0 && !service.created);
#else
    CHECK(espos_cron_boot() == -77 && service.requests == 1 && !service.created);
    service.result = ESP_OK;
    CHECK(espos_cron_boot() == ESP_OK && service.requests == 2 && service.created);
#endif
#endif
    // Suppressing SDK autostart never suppresses explicit Aspect/API startup.
    service.result = ESP_OK;
    CHECK(service.start() == ESP_OK && service.created);
    std::puts("Cron legacy/Aspect/explicit startup contract passed");
}
