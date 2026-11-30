#pragma once

#include "espos/CronSchedule.h"
#include "sdkconfig.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace espos::cron {

using JobId = std::uint64_t;
inline constexpr JobId invalid_job_id = 0;
inline constexpr std::size_t job_name_size = 32;

/** A stopped job remains inspectable until remove(); it cannot be resumed. */
enum class JobState { Scheduled, Queued, Running, Paused, Stopped };

struct JobOptions {
    const char* name = nullptr;       ///< Copied; 1–31 bytes plus the terminator.
    bool start_paused = false;
};

/** A consistent snapshot, copied under the scheduler mutex. Times ending in
 * _us use esp_timer's monotonic microsecond clock; _utc values are UNIX seconds.
 * UTC calendars wait for a system clock of at least 2020-01-01. */
struct JobInfo {
    JobId id = invalid_job_id;
    char name[job_name_size]{};
    Schedule schedule{};
    JobState state = JobState::Stopped;
    bool callback_running = false;
    bool awaiting_clock = false;
    std::uint64_t runs = 0;
    // Counts observed due invocations suppressed by overruns or a full queue.
    // Interval gaps are counted exactly; calendar jumps coalesce to one check.
    std::uint64_t skipped_runs = 0;
    std::uint64_t next_due_us = 0;
    std::int64_t next_due_utc = 0;
    std::uint64_t last_start_us = 0, last_finish_us = 0;
    std::int64_t last_start_utc = 0;
    esp_err_t last_error = ESP_OK;
};

struct ServiceInfo {
    bool started = false;
    BaseType_t configured_core = 0;
    UBaseType_t configured_priority = CONFIG_ESPOS_CRON_PRIORITY;
    BaseType_t observed_core = -1;    ///< -1 until the dispatch task first runs.
    UBaseType_t observed_priority = 0;
    unsigned workers = CONFIG_ESPOS_CRON_WORKERS;
    std::size_t capacity = CONFIG_ESPOS_CRON_CAPACITY;
};

class Scheduler;

/** Valid only during its callback. Do not retain this object. Cancellation is
 * cooperative: return normally when stop_requested()/pause_requested() is set.
 * Never delete the worker task or call vTaskDelete(nullptr) from a callback. */
class JobContext final {
public:
    JobContext(const JobContext&) = delete;
    JobContext& operator=(const JobContext&) = delete;
    JobId id() const noexcept { return id_; }
    bool stop_requested() const;
    bool pause_requested() const;
    /** Cancellation-aware delay in FreeRTOS ticks. False means stop or pause.
     * Zero yields; portMAX_DELAY waits until interruption. */
    bool delay(TickType_t ticks) const;
private:
    friend class Scheduler;
    JobContext(JobId id, EventGroupHandle_t events) : id_(id), events_(events) {}
    JobId id_;
    EventGroupHandle_t events_;
};

using JobFunction = void (*)(JobContext& context, void* argument);

/** Built-in fixed-capacity cron service. APIs are task-context only, not ISR
 * safe. The dispatcher is pinned to core 0 at high priority. User callbacks run
 * on a bounded lower-priority worker pool, outside scheduler locks. A job never
 * overlaps itself. A slow callback occupies a worker, not the dispatcher.
 *
 * Built-in ESP-OS startup calls start() through Aspect after SDK readiness.
 * Legacy/custom apps retain the SDK initializer when
 * CONFIG_ESPOS_CRON_AUTOSTART=y. No cron app_main wrapper is installed. */
class Scheduler final {
public:
    static Scheduler& instance();
    /** Idempotent. Called by Aspect or the legacy component boot initializer. */
    esp_err_t start();
    ServiceInfo service_info() const;

    /** Register a recurring job. The first interval run is after one complete
     * interval; calendar rules choose the next strictly future UTC occurrence.
     * Seconds/minutes/hours/days/weeks are monotonic fixed durations, with a day
     * equal to 24 hours. Weekly/monthly rules use UTC; set the system time with
     * SNTP or settimeofday before expecting calendar execution.
     *
     * Callback and borrowed argument must stay valid until stop()+wait_idle()
     * succeeds. The name is copied. Full storage returns ESP_ERR_NO_MEM; invalid
     * names/rules/callbacks return ESP_ERR_INVALID_ARG. Failure writes ID 0. */
    esp_err_t schedule(const JobOptions& options, const Schedule& rule,
                       JobFunction callback, void* argument, JobId& id);
    esp_err_t every_seconds(const JobOptions& options, std::uint64_t n, JobFunction fn, void* arg, JobId& id);
    esp_err_t every_minutes(const JobOptions& options, std::uint64_t n, JobFunction fn, void* arg, JobId& id);
    esp_err_t every_hours(const JobOptions& options, std::uint64_t n, JobFunction fn, void* arg, JobId& id);
    esp_err_t every_days(const JobOptions& options, std::uint64_t n, JobFunction fn, void* arg, JobId& id);
    esp_err_t every_weeks(const JobOptions& options, std::uint64_t n, JobFunction fn, void* arg, JobId& id);

    /** Pause prevents future invocations and invalidates queued work. An active
     * callback may finish; pause wakes its JobContext::delay(). Idempotent for
     * paused jobs. Stopped jobs cannot be paused or resumed. */
    esp_err_t pause(JobId id);
    /** Resume a paused job. Intervals restart after one complete interval;
     * calendars keep their original week/month phase and skip missed dates. */
    esp_err_t resume(JobId id);
    /** Terminal cooperative stop, idempotent. Prevents new invocations and
     * wakes a callback's delay. Does not kill a running callback. */
    esp_err_t stop(JobId id);
    /** Wait until no callback or valid queued work remains. Can be called after
     * pause or stop. ESP_ERR_TIMEOUT leaves the job untouched. Waiting on the
     * calling job's own active callback is rejected. Blocking waits on another
     * busy job from a cron worker are also rejected, preventing pool deadlock;
     * timeout=0 can poll another job without blocking. */
    esp_err_t wait_idle(JobId id, TickType_t timeout = portMAX_DELAY);
    /** Remove only a stopped, idle job with no active waiters. Later jobs have
     * new IDs, so a stale ID cannot control a reused slot. */
    esp_err_t remove(JobId id);
    esp_err_t get_info(JobId id, JobInfo& output) const;
    /** Returns total registered count and copies at most output_capacity.
     * snapshot(nullptr,0) queries the count without allocating. */
    std::size_t snapshot(JobInfo* output, std::size_t output_capacity) const;
    /** Wake the dispatcher after an application changes wall time. Clock
     * changes are also detected within CONFIG_ESPOS_CRON_CLOCK_CHECK_MS. */
    void notify_clock_changed();

    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;
private:
    struct Record {
        JobInfo info{};
        JobFunction callback = nullptr;
        void* argument = nullptr;
        std::uint64_t generation = 0;
        bool queued = false, running = false;
        std::int64_t anchor_utc = 0, calendar_watermark = 0;
        std::size_t waiters = 0;
        TaskHandle_t active_worker = nullptr;
        StaticEventGroup_t event_storage{};
        EventGroupHandle_t events = nullptr;
    };
    struct Work { JobId id; std::uint64_t generation; };
    struct Worker {
        Scheduler* owner = nullptr;
        StaticTask_t control{};
        alignas(portBYTE_ALIGNMENT) StackType_t stack[(CONFIG_ESPOS_CRON_WORKER_STACK_BYTES + sizeof(StackType_t)-1)/sizeof(StackType_t)]{};
        TaskHandle_t handle = nullptr;
    };
    Scheduler();
    esp_err_t create_tasks();
    Record* find(JobId id);
    const Record* find(JobId id) const;
    void wake();
    void halt(Record& record, esp_err_t error);
    bool arm(Record& record, std::uint64_t monotonic, std::int64_t utc);
    static void dispatch_entry(void* argument);
    static void worker_entry(void* argument);
    void dispatch();
    void work();

    StaticSemaphore_t mutex_storage_{};
    SemaphoreHandle_t mutex_ = nullptr;
    StaticQueue_t queue_storage_{};
    QueueHandle_t queue_ = nullptr;
    alignas(Work) std::uint8_t queue_bytes_[CONFIG_ESPOS_CRON_QUEUE_LENGTH * sizeof(Work)]{};
    std::array<Record, CONFIG_ESPOS_CRON_CAPACITY> records_{};
    std::array<Worker, CONFIG_ESPOS_CRON_WORKERS> workers_{};
    StaticTask_t dispatcher_control_{};
    alignas(portBYTE_ALIGNMENT) StackType_t dispatcher_stack_[(CONFIG_ESPOS_CRON_STACK_BYTES + sizeof(StackType_t)-1)/sizeof(StackType_t)]{};
    TaskHandle_t dispatcher_ = nullptr;
    bool started_ = false, start_failed_ = false;
    JobId next_id_ = 1;
    BaseType_t observed_core_ = -1;
    UBaseType_t observed_priority_ = 0;
};
}
