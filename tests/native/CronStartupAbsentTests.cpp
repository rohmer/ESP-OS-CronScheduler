#include "espos/CronScheduler.h"
#include <cstdio>
#include <cstdlib>
esp_err_t espos_cron_boot();
int main()
{
    auto& service = espos::cron::Scheduler::instance();
    if (espos_cron_boot() != ESP_OK || service.requests != 1 || !service.created) std::abort();
    std::puts("Cron absent weak marker retains legacy SDK startup");
}
