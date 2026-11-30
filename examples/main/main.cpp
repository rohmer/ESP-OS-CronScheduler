#include "espos/CronScheduler.h"
#include "esp_err.h"
#include "esp_log.h"
#include <inttypes.h>

namespace {
using namespace espos::cron;
constexpr char tag[] = "cron-example";

// Runs on a lower-priority shared worker. Return normally; keep callbacks
// bounded or use context.delay() so pause/stop can interrupt a wait.
void report(JobContext& context, void*)
{
    if (context.stop_requested() || context.pause_requested()) return;
    JobInfo info;
    if (Scheduler::instance().get_info(context.id(), info) == ESP_OK)
        ESP_LOGI(tag, "%s: job %" PRIu64, info.name, context.id());
}
}

extern "C" void app_main()
{
    using namespace espos::cron;
    auto& cron = Scheduler::instance(); // Already started by ESP-OS boot.
    JobId seconds, minutes, hours, days, weekly, monthly;
    ESP_ERROR_CHECK(cron.every_seconds({"heartbeat"}, 5, report, nullptr, seconds));
    ESP_ERROR_CHECK(cron.every_minutes({"sample"}, 2, report, nullptr, minutes));
    ESP_ERROR_CHECK(cron.every_hours({"hourly"}, 1, report, nullptr, hours));
    ESP_ERROR_CHECK(cron.every_days({"daily"}, 1, report, nullptr, days));

    // Monday at 09:00 UTC and the first of each month at 00:00 UTC.
    // Calendar jobs wait until your application sets the system clock.
    ESP_ERROR_CHECK(cron.schedule({"weekly"}, Schedule::weekly(1, 9), report, nullptr, weekly));
    ESP_ERROR_CHECK(cron.schedule({"monthly"}, Schedule::monthly(1), report, nullptr, monthly));

    ESP_ERROR_CHECK(cron.pause(hours));
    ESP_ERROR_CHECK(cron.resume(hours));
    JobInfo info;
    ESP_ERROR_CHECK(cron.get_info(seconds, info));
    const auto service = cron.service_info();
    ESP_LOGI(tag, "dispatcher core=%d priority=%u; registered=%u; heartbeat due=%" PRIu64 " us",
             static_cast<int>(service.observed_core), static_cast<unsigned>(service.observed_priority),
             static_cast<unsigned>(cron.snapshot(nullptr, 0)), info.next_due_us);

    // Stop prevents future invocations. Wait before destroying any borrowed
    // callback argument, then remove the stopped job to release its slot.
    ESP_ERROR_CHECK(cron.stop(days));
    ESP_ERROR_CHECK(cron.wait_idle(days, pdMS_TO_TICKS(1000)));
    ESP_ERROR_CHECK(cron.remove(days));
}
