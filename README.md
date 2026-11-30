# ESP-OS cron scheduler

Built into every ESP-OS profile. A core-0 dispatcher starts at boot with default
priority 20; lower-priority workers execute recurring callbacks. Supports
elapsed seconds, minutes, hours, days and weeks, plus UTC weekly/monthly rules.

Built-in Minimal and Full applications let Aspect call `Scheduler::start()`
after SDK readiness and wait for the dispatcher to report its actual core and
priority. The weak `espos_startup_uses_aspect` marker suppresses early task
creation; task creation is not performed twice. Legacy/custom applications
without that marker (or returning false) retain the pre-FreeRTOS SDK initializer
when `CONFIG_ESPOS_CRON_AUTOSTART=y`. Disabling that legacy initializer does not
disable an explicit `start()` call, including the Aspect cron action.

Include [`espos/CronScheduler.h`](include/espos/CronScheduler.h). The documented
API provides scheduling, pause/resume, cooperative stop, idle waits, removal,
job snapshots and service inspection. See the
[complete guide](docs/cron-scheduler.md) and
[example application](examples/main/main.cpp).

The portable [`CronSchedule`](include/espos/CronSchedule.h) helpers have native
tests in `tests/native`; firmware runtime and boot behavior are checked with
ESP-IDF and QEMU. Calendar rules require the application to set the wall clock.
