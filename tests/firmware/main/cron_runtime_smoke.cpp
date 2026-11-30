#include "espos/CronScheduler.h"
#include "espos/Trace.h"
#include "esp_timer.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/time.h>

using namespace espos::cron;

#define CHECK(test) do { if (!(test)) { std::printf("CRON_SMOKE_FAILED line=%u condition=%s\n", __LINE__, #test); std::fflush(stdout); std::abort(); } } while (false)

namespace {
std::atomic<unsigned> interval_calls{0}, weekly_calls{0}, monthly_calls{0};
std::atomic<unsigned> block_entries{0}, block_pause_exits{0}, block_stop_exits{0};
std::atomic<unsigned> queued_calls{0}, callback_priority{0}, callback_core{99};
std::atomic<unsigned> self_wait_rejected{0};

void counter(JobContext& context, void* argument)
{
    CHECK(context.id() != invalid_job_id);
    callback_priority.store(uxTaskPriorityGet(nullptr));
    callback_core.store(xPortGetCoreID());
    static_cast<std::atomic<unsigned>*>(argument)->fetch_add(1);
}

void blocking(JobContext& context, void*)
{
    CHECK(Scheduler::instance().wait_idle(context.id(), 0) == ESP_ERR_INVALID_STATE);
    self_wait_rejected.fetch_add(1);
    block_entries.fetch_add(1);
    CHECK(!context.delay(portMAX_DELAY));
    if (context.stop_requested()) block_stop_exits.fetch_add(1);
    else if (context.pause_requested()) block_pause_exits.fetch_add(1);
    else CHECK(false);
}

void wait_counter(const std::atomic<unsigned>& value, unsigned wanted, unsigned timeout_ms)
{
    const auto deadline = esp_timer_get_time() + static_cast<std::int64_t>(timeout_ms) * 1000;
    while (value.load() < wanted && esp_timer_get_time() < deadline) vTaskDelay(pdMS_TO_TICKS(10));
    CHECK(value.load() >= wanted);
}

void stop_remove(Scheduler& scheduler, JobId id)
{
    CHECK(scheduler.stop(id) == ESP_OK);
    CHECK(scheduler.stop(id) == ESP_OK);
    CHECK(scheduler.wait_idle(id, pdMS_TO_TICKS(1000)) == ESP_OK);
    JobInfo info;
    CHECK(scheduler.get_info(id, info) == ESP_OK);
    CHECK(info.state == JobState::Stopped && !info.callback_running);
    CHECK(scheduler.remove(id) == ESP_OK);
    CHECK(scheduler.get_info(id, info) == ESP_ERR_NOT_FOUND);
}
}

extern "C" void app_main()
{
    auto& scheduler = Scheduler::instance();
    // No explicit start is needed: the component boot initializer ran first.
    const auto service = scheduler.service_info();
    CHECK(service.started);
    CHECK(service.observed_core == 0);
    CHECK(service.observed_priority == CONFIG_ESPOS_CRON_PRIORITY);
    CHECK(service.configured_priority >= 10);
    CHECK(service.workers == 1);
    CHECK(scheduler.start() == ESP_OK); // Idempotent; no duplicate service task.
    CHECK(scheduler.snapshot(nullptr, 0) == 0);
    CHECK(espos_trace_is_running()); // Existing app_main trace wrapper coexists.
    std::printf("CRON_BOOT_READY core=%d priority=%u workers=%u\n", service.observed_core,
                static_cast<unsigned>(service.observed_priority), service.workers);

    JobInfo info;
    JobId invalid = 123;
    CHECK(scheduler.every_seconds({"invalid"}, 0, counter, &interval_calls, invalid) == ESP_ERR_INVALID_ARG);
    CHECK(invalid == invalid_job_id);

    // Fixed-duration helper registration and copied names work without waiting
    // minutes/days/weeks in a firmware test.
    struct UnitCase { IntervalUnit unit; std::uint64_t expected; };
    const UnitCase cases[] = {
        {IntervalUnit::Minutes, 120000000}, {IntervalUnit::Hours, 7200000000ULL},
        {IntervalUnit::Days, 172800000000ULL}, {IntervalUnit::Weeks, 1209600000000ULL}};
    for (const auto& c : cases) {
        JobId id;
        char name[] = "copied schedule";
        const JobOptions options{name, true};
        esp_err_t result = ESP_FAIL;
        switch (c.unit) {
        case IntervalUnit::Minutes: result = scheduler.every_minutes(options, 2, counter, &interval_calls, id); break;
        case IntervalUnit::Hours: result = scheduler.every_hours(options, 2, counter, &interval_calls, id); break;
        case IntervalUnit::Days: result = scheduler.every_days(options, 2, counter, &interval_calls, id); break;
        case IntervalUnit::Weeks: result = scheduler.every_weeks(options, 2, counter, &interval_calls, id); break;
        default: CHECK(false);
        }
        CHECK(result == ESP_OK);
        std::memset(name, 'x', sizeof name);
        CHECK(scheduler.get_info(id, info) == ESP_OK);
        CHECK(std::strcmp(info.name, "copied schedule") == 0);
        CHECK(info.schedule.interval_us == c.expected);
        CHECK(info.state == JobState::Paused);
        stop_remove(scheduler, id);
    }

    timeval unset{};
    CHECK(settimeofday(&unset, nullptr) == 0);
    scheduler.notify_clock_changed();
    JobId weekly, monthly, interval;
    CHECK(scheduler.schedule({"weekly UTC"}, Schedule::weekly(4, 12, 0, 3), counter, &weekly_calls, weekly) == ESP_OK);
    CHECK(scheduler.schedule({"monthly UTC"}, Schedule::monthly(1, 12, 0, 4), counter, &monthly_calls, monthly) == ESP_OK);
    CHECK(scheduler.get_info(weekly, info) == ESP_OK && info.awaiting_clock);
    CHECK(scheduler.get_info(monthly, info) == ESP_OK && info.awaiting_clock);
    CHECK(scheduler.every_seconds({"every second"}, 1, counter, &interval_calls, interval) == ESP_OK);
    JobInfo snapshot[3];
    CHECK(scheduler.snapshot(snapshot, 3) == 3);
    // 2026-01-01 is Thursday. These are actual near-term calendar callbacks,
    // not a conversion of the calendar rules into interval jobs.
    timeval synchronized{1767268800, 0};
    CHECK(settimeofday(&synchronized, nullptr) == 0);
    scheduler.notify_clock_changed();
    wait_counter(interval_calls, 2, 2500);
    CHECK(scheduler.wait_idle(interval, pdMS_TO_TICKS(500)) == ESP_OK);
    CHECK(scheduler.get_info(interval, info) == ESP_OK && info.runs >= 2);
    CHECK(callback_priority.load() < service.observed_priority);
    CHECK(callback_core.load() < 2);
    CHECK(scheduler.pause(interval) == ESP_OK);
    CHECK(scheduler.wait_idle(interval, pdMS_TO_TICKS(500)) == ESP_OK);
    const auto paused_count = interval_calls.load();
    vTaskDelay(pdMS_TO_TICKS(1200));
    CHECK(interval_calls.load() == paused_count);
    CHECK(scheduler.get_info(interval, info) == ESP_OK && info.state == JobState::Paused);
    wait_counter(weekly_calls, 1, 2000);
    wait_counter(monthly_calls, 1, 2000);
    CHECK(weekly_calls.load() == 1 && monthly_calls.load() == 1);
    CHECK(scheduler.resume(interval) == ESP_OK);
    wait_counter(interval_calls, paused_count + 1, 1300);
    stop_remove(scheduler, interval);
    stop_remove(scheduler, weekly);
    stop_remove(scheduler, monthly);
    std::printf("CRON_INTERVAL_CALENDAR_OK interval=%u weekly=%u monthly=%u callback_priority=%u\n",
                interval_calls.load(), weekly_calls.load(), monthly_calls.load(), callback_priority.load());

    // An active callback cooperatively exits when paused and can be resumed.
    JobId blocker, queued;
    CHECK(scheduler.every_seconds({"blocking callback"}, 1, blocking, nullptr, blocker) == ESP_OK);
    wait_counter(block_entries, 1, 1300);
    CHECK(scheduler.get_info(blocker, info) == ESP_OK && info.callback_running);
    CHECK(scheduler.pause(blocker) == ESP_OK);
    CHECK(scheduler.wait_idle(blocker, pdMS_TO_TICKS(500)) == ESP_OK);
    CHECK(block_pause_exits.load() == 1);
    CHECK(scheduler.resume(blocker) == ESP_OK);
    wait_counter(block_entries, 2, 1300);

    // The only worker is occupied. Pause/resume invalidate the ticket already
    // waiting in its queue; resuming must wait a fresh complete interval.
    CHECK(scheduler.every_seconds({"queued callback"}, 1, counter, &queued_calls, queued) == ESP_OK);
    vTaskDelay(pdMS_TO_TICKS(1100));
    CHECK(scheduler.get_info(queued, info) == ESP_OK && info.state == JobState::Queued);
    CHECK(scheduler.pause(queued) == ESP_OK);
    CHECK(scheduler.resume(queued) == ESP_OK);
    CHECK(scheduler.stop(blocker) == ESP_OK);
    CHECK(scheduler.wait_idle(blocker, pdMS_TO_TICKS(500)) == ESP_OK);
    CHECK(block_stop_exits.load() == 1 && self_wait_rejected.load() == 2);
    vTaskDelay(pdMS_TO_TICKS(150));
    CHECK(queued_calls.load() == 0);
    wait_counter(queued_calls, 1, 1300);
    CHECK(queued_calls.load() == 1);
    stop_remove(scheduler, queued);
    stop_remove(scheduler, blocker);
    CHECK(scheduler.snapshot(nullptr, 0) == 0);
    std::puts("CRON_CONTROL_RACES_OK");
    espos_trace_user("cron smoke complete", 1);
    std::puts("ESPOS_CRON_SMOKE_DONE");
    std::fflush(stdout);
}
