# Built-in cron scheduler

ESP-OS starts the cron service automatically in both Minimal and Full builds.
Its dispatcher runs on **core 0 at priority 20** by default. It blocks until a
deadline or a schedule change, and dispatches callbacks to a lower-priority
worker. User callbacks run outside the scheduler lock and cannot hold up the
dispatcher by doing slow work.

Built-in Minimal and Full applications start the service through Aspect after
the SDK readiness gate. Aspect waits until the dispatcher reports its actual
core and priority before dependent services start. Those applications expose
the `espos_startup_uses_aspect` marker, which suppresses pre-scheduler creation.

Legacy/custom applications without that marker, or returning false, retain
ESP-IDF's pre-FreeRTOS initializer when `CONFIG_ESPOS_CRON_AUTOSTART=y`. No cron
`app_main` wrapper is needed; tracing can coexist. Disabling the legacy automatic
initializer does not disable the idempotent `Scheduler::start()` API or an
explicit Aspect startup action.

The public API is [CronScheduler.h](../include/espos/CronScheduler.h).
Add `cron_scheduler` to another component's `REQUIRES` or `PRIV_REQUIRES`, and
include `espos/CronScheduler.h`. ESP-OS's `main` already depends on the service.
Call control functions from normal FreeRTOS tasks, including `app_main`, rather
than ISRs or global constructors.

## Register jobs

```cpp
#include "espos/CronScheduler.h"
#include "esp_err.h"
#include "esp_log.h"

using namespace espos::cron;

void sample(JobContext& context, void*)
{
    if (context.stop_requested() || context.pause_requested()) return;
    ESP_LOGI("sample", "cron callback");
}

void register_jobs()
{
    auto& cron = Scheduler::instance();
    JobId heartbeat, weekly_report, monthly_report;
    ESP_ERROR_CHECK(cron.every_seconds({"heartbeat"}, 10, sample, nullptr, heartbeat));
    ESP_ERROR_CHECK(cron.schedule({"weekly report"}, Schedule::weekly(1, 9, 30),
                                  sample, nullptr, weekly_report));
    ESP_ERROR_CHECK(cron.schedule({"monthly report"}, Schedule::monthly(1, 0, 5),
                                  sample, nullptr, monthly_report));
}
```

This registers a ten-second interval, Monday at 09:30 UTC, and the first of each
month at 00:05 UTC. Keep the returned IDs if the application needs to control
those jobs later. Duplicate names are allowed; IDs identify individual jobs.

| Function / rule | Meaning |
| --- | --- |
| `every_seconds(options, n, fn, arg, id)` | Every N elapsed seconds |
| `every_minutes(options, n, fn, arg, id)` | Every N elapsed minutes |
| `every_hours(options, n, fn, arg, id)` | Every N elapsed hours |
| `every_days(options, n, fn, arg, id)` | Every N periods of 24 hours |
| `every_weeks(options, n, fn, arg, id)` | Every N periods of seven days |
| `Schedule::weekly(day, hour, minute, second, every_weeks)` | A weekday and UTC time, every N calendar weeks; Sunday=0, Saturday=6 |
| `Schedule::monthly(day, hour, minute, second, every_months)` | A day of month and UTC time, every N calendar months; day=1..31 |
| `schedule(options, rule, fn, arg, id)` | Register a calendar rule or a `Schedule::interval` rule |

Intervals use `esp_timer` monotonic time, so setting the wall clock does not
move them. The first run is after one complete interval, and later deadlines
keep their original phase. An overdue job runs at most once; missed intervals
are counted and skipped instead of producing a burst of callbacks. A job never
overlaps itself, including when there is more than one worker.

Calendar schedules use UTC, independently of the process's `TZ` setting. They
wait with `awaiting_clock=true` until the system clock is at least 2020-01-01.
This plausibility check does not synchronize time: configure SNTP, GPS time, or
call `settimeofday` in the application. `notify_clock_changed()` wakes the
dispatcher immediately after a time adjustment; periodic checks also detect it.

Calendar rules select the next strictly future occurrence. Every-N-week/month
phase is anchored to the registration week/month, or the first usable clock
when registered before time synchronization. Missing dates are skipped: a job
on day 31 does not run in April. An impossible phase, such as April 31 every
twelve months anchored in April, is rejected when a valid clock is available.
A previously waiting rule that cannot produce a date stops with a recorded
error. Calendar calculations support years 2020 through 9999.

A forward clock jump coalesces overdue calendar work into one due check. A
backward jump does not repeat occurrences already handled. Pausing and resuming
keeps the original calendar phase and skips dates missed during the pause.

## Pause, resume, stop and remove

```cpp
auto& cron = espos::cron::Scheduler::instance();
ESP_ERROR_CHECK(cron.pause(id));
ESP_ERROR_CHECK(cron.wait_idle(id, pdMS_TO_TICKS(2000)));
// No callback is active; the job remains registered and inspectable.
ESP_ERROR_CHECK(cron.resume(id));

ESP_ERROR_CHECK(cron.stop(id));
ESP_ERROR_CHECK(cron.wait_idle(id, pdMS_TO_TICKS(2000)));
ESP_ERROR_CHECK(cron.remove(id));
```

`pause` prevents future invocations, invalidates queued work and wakes an active
callback's cancellation-aware delay. The running callback must return normally.
`resume` starts an interval's next run after one complete interval; it preserves
a calendar job's phase. `stop` is terminal and idempotent: a stopped job cannot
be resumed. Create a new job to restart it.

`wait_idle` waits for running or valid queued work to finish. A timeout returns
`ESP_ERR_TIMEOUT` and leaves the job registered. Do not free a callback's borrowed
argument until stopping and waiting have succeeded. A callback cannot wait on
itself, and blocking on another busy job from a cron worker is rejected to
prevent worker-pool deadlock. Zero-timeout polling of another job is allowed.

`remove` releases a stopped, idle record with no active waiters. Later jobs get
different IDs, so a stale ID cannot control a reused slot. IDs and registrations
belong to the current boot; schedules are not stored in flash. Register the
application's jobs again during its startup.

Callbacks may register or control jobs, since they run outside the scheduler
mutex. They must return normally; never delete or suspend the shared worker.
For a longer operation, check `stop_requested()` / `pause_requested()` or use
`context.delay(ticks)`, which returns false when either control interrupts it.
The context is valid only for that invocation and must not be retained.

## Examine jobs and the service

```cpp
espos::cron::JobInfo info;
ESP_ERROR_CHECK(cron.get_info(id, info));

// Fixed static storage avoids putting a large snapshot on a small task stack.
static espos::cron::JobInfo jobs[8];
const size_t total_registered = cron.snapshot(jobs, 8);
const auto service = cron.service_info();
```

`get_info` copies a consistent snapshot with the job ID, copied name, rule,
state, whether its callback is running, whether it is waiting for a clock,
execution and skipped counts, next deadline, last start/finish times and last
internal scheduling error. State is `Scheduled`, `Queued`, `Running`, `Paused`
or `Stopped`; a paused or stopped job may still have a callback finishing.

Fields ending in `_us` are monotonic microseconds. Fields ending in `_utc` are
Unix seconds. Calendar skipped counts describe observed due checks, while
interval missed counts are exact. A full work queue skips that invocation and
records the error instead of blocking the dispatcher.

`snapshot` returns the total number registered, including stopped jobs awaiting
removal, and copies only as many records as fit. Use `snapshot(nullptr, 0)` to
query the count. `service_info` reports startup state, core 0, configured
priority, observed startup core/priority, worker count and capacity.

Successful controls return `ESP_OK`. Unknown or removed IDs return
`ESP_ERR_NOT_FOUND`; incompatible lifecycle operations return
`ESP_ERR_INVALID_STATE`. Invalid names, callbacks and scheduling rules return
`ESP_ERR_INVALID_ARG`. A full registry returns `ESP_ERR_NO_MEM`, and failed
registration writes ID zero. Names are copied and must contain 1–31 bytes.
Callback pointers and borrowed arguments must remain valid through stop/wait.

## Configuration and example

Menuconfig's **ESP-OS cron scheduler** menu exposes these defaults:

| SDK option | Default |
| --- | --- |
| `CONFIG_ESPOS_CRON_AUTOSTART` | `y` |
| `CONFIG_ESPOS_CRON_CAPACITY` | 32 registered jobs |
| `CONFIG_ESPOS_CRON_QUEUE_LENGTH` | 16 pending invocations |
| `CONFIG_ESPOS_CRON_PRIORITY` | 20, pinned to core 0 |
| `CONFIG_ESPOS_CRON_WORKERS` | 1, without fixed core affinity |
| `CONFIG_ESPOS_CRON_WORKER_PRIORITY` | 2 |
| `CONFIG_ESPOS_CRON_STACK_BYTES` | 4096 bytes |
| `CONFIG_ESPOS_CRON_WORKER_STACK_BYTES` | 4096 bytes per worker |
| `CONFIG_ESPOS_CRON_CLOCK_CHECK_MS` | 1000 ms |

Registry storage, queues, event groups and service stacks are static. Scheduling
a job does not allocate its own FreeRTOS task or stack. Increase the worker
stack for callbacks that need more space; increase the worker count if separate
jobs need concurrency. Stop and remove finished jobs to reclaim registry slots.

The [standalone example](../examples/main/main.cpp) demonstrates all period
units, weekly/monthly rules, inspection and lifecycle controls. With ESP-IDF
6.1 activated, build it from `ESPOS/examples/cron`:

```sh
idf.py set-target esp32s3
idf.py build
```

Use `esp32p4` for the P4 toolchain. A build does not flash a board. The existing
[TaskScheduler](../components/task_scheduler/README.md) remains available for
independent native tasks with their own priority and stack; cron jobs share a
bounded worker pool.
