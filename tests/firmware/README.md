# Cron firmware integration test

This standalone ESP-IDF project tests the actual cron component with ESP-OS's
copied FreeRTOS kernel. It enables normal trace streaming to verify that cron's
automatic boot initializer coexists with the trace `app_main` wrapper. Its own
`app_main` does not initialize the cron service.

From this directory in an activated ESP-IDF 6.1 terminal:

```sh
idf.py set-target esp32s3
idf.py build
python ../../../../tools/qemu/run.py --project . --backend native
```

The bundled QEMU runtime must be installed for your host. Wait for
`ESPOS_CRON_SMOKE_DONE`, then stop QEMU with Ctrl+C. A failure prints
`CRON_SMOKE_FAILED` and aborts. The checks take about ten seconds in QEMU;
normal `@ETR` records appear alongside the test's progress messages.

The test verifies observed dispatcher core 0 and priority 20, lower-priority
callbacks, interval helpers and copied names, clock-waiting calendar jobs,
actual weekly/monthly UTC callbacks, pause/resume/stop, stale job IDs,
cooperative cancellation of a running callback, self-wait rejection, and
invalidation of queued work when a job is paused and resumed. The calendar
checks set the emulated system clock; they do not change the host clock.

The same source can compile for ESP32-P4 using `idf.py set-target esp32p4` in
a separate build directory. The bundled graphical QEMU workflow supports
ESP32-S3; an ESP32-P4 compile does not establish physical-board behavior.
