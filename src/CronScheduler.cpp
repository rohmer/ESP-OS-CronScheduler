#include "espos/CronScheduler.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <cstring>
#include <ctime>
#include <limits>
#include <sys/time.h>

namespace espos::cron {
namespace {
constexpr EventBits_t stop_bit = 1U, pause_bit = 2U, idle_bit = 4U;
constexpr auto forever = std::numeric_limits<std::uint64_t>::max();
static_assert(CONFIG_ESPOS_CRON_PRIORITY < configMAX_PRIORITIES, "Cron dispatcher priority exceeds FreeRTOS range");
static_assert(CONFIG_ESPOS_CRON_WORKER_PRIORITY < CONFIG_ESPOS_CRON_PRIORITY, "Cron workers must have lower priority than dispatch");

class Lock final {
public:
    explicit Lock(SemaphoreHandle_t mutex) : mutex_(mutex) { xSemaphoreTake(mutex_, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(mutex_); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
private:
    SemaphoreHandle_t mutex_;
};
bool clock_valid(std::int64_t utc) { return utc >= minimum_calendar_utc && utc < maximum_calendar_utc; }
std::uint64_t monotonic_now() { return static_cast<std::uint64_t>(esp_timer_get_time()); }
std::int64_t utc_now(std::uint32_t* fractional_us = nullptr) {
    timeval now{};
    if (gettimeofday(&now, nullptr) != 0) return -1;
    if (fractional_us) *fractional_us = static_cast<std::uint32_t>(now.tv_usec);
    return static_cast<std::int64_t>(now.tv_sec);
}
void add_saturated(std::uint64_t& counter, std::uint64_t amount) {
    counter += std::min(amount, forever - counter);
}
TickType_t wait_ticks(std::uint64_t microseconds) {
    if (microseconds == forever) return portMAX_DELAY;
    const auto maximum = (static_cast<std::uint64_t>(portMAX_DELAY) - 1) * 1000000 / configTICK_RATE_HZ;
    if (microseconds >= maximum) return portMAX_DELAY - 1;
    return static_cast<TickType_t>(std::max<std::uint64_t>(1, (microseconds * configTICK_RATE_HZ + 999999) / 1000000));
}
}

bool JobContext::stop_requested() const { return (xEventGroupGetBits(events_) & stop_bit) != 0; }
bool JobContext::pause_requested() const { return (xEventGroupGetBits(events_) & pause_bit) != 0; }
bool JobContext::delay(TickType_t ticks) const {
    if (!ticks) { taskYIELD(); return !(xEventGroupGetBits(events_) & (stop_bit | pause_bit)); }
    return !(xEventGroupWaitBits(events_, stop_bit | pause_bit, pdFALSE, pdFALSE, ticks) & (stop_bit | pause_bit));
}

Scheduler& Scheduler::instance() { static Scheduler scheduler; return scheduler; }

Scheduler::Scheduler() {
    mutex_ = xSemaphoreCreateMutexStatic(&mutex_storage_);
    queue_ = xQueueCreateStatic(CONFIG_ESPOS_CRON_QUEUE_LENGTH, sizeof(Work), queue_bytes_, &queue_storage_);
    for (auto& record : records_) record.events = xEventGroupCreateStatic(&record.event_storage);
    for (auto& worker : workers_) worker.owner = this;
}

esp_err_t Scheduler::create_tasks() {
    if (started_) return ESP_OK;
    if (start_failed_) return ESP_ERR_INVALID_STATE;
    if (!mutex_ || !queue_) return ESP_ERR_NO_MEM;
    for (const auto& record : records_) if (!record.events) return ESP_ERR_NO_MEM;
    for (std::size_t i = 0; i < workers_.size(); ++i) {
        // Fixed names fit IDF's default 16-character task name storage.
        char name[] = "espos_cron_w0";
        name[12] = static_cast<char>('0' + i);
        auto& worker = workers_[i];
        worker.handle = xTaskCreateStaticPinnedToCore(worker_entry, name, sizeof(worker.stack), &worker,
            CONFIG_ESPOS_CRON_WORKER_PRIORITY, worker.stack, &worker.control, tskNO_AFFINITY);
        if (!worker.handle) { start_failed_ = true; return ESP_ERR_NO_MEM; }
    }
    dispatcher_ = xTaskCreateStaticPinnedToCore(dispatch_entry, "espos_cron", sizeof(dispatcher_stack_), this,
        CONFIG_ESPOS_CRON_PRIORITY, dispatcher_stack_, &dispatcher_control_, 0);
    if (!dispatcher_) { start_failed_ = true; return ESP_ERR_NO_MEM; }
    started_ = true;
    return ESP_OK;
}

esp_err_t Scheduler::start() {
    // Like esp_timer's SDK initializer, boot only allocates static objects and
    // creates tasks here. Taking a mutex before scheduling can associate its
    // ownership with a different newly-created TCB, so do not take one yet.
    if (xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED) return create_tasks();
    Lock lock(mutex_);
    return create_tasks();
}

ServiceInfo Scheduler::service_info() const {
    Lock lock(mutex_);
    ServiceInfo result;
    result.started = started_;
    result.observed_core = observed_core_;
    result.observed_priority = observed_priority_;
    return result;
}

Scheduler::Record* Scheduler::find(JobId id) {
    for (auto& record : records_) if (id && record.info.id == id) return &record;
    return nullptr;
}
const Scheduler::Record* Scheduler::find(JobId id) const {
    for (const auto& record : records_) if (id && record.info.id == id) return &record;
    return nullptr;
}
void Scheduler::wake() { if (dispatcher_) xTaskNotifyGive(dispatcher_); }
void Scheduler::notify_clock_changed() { Lock lock(mutex_); wake(); }

void Scheduler::halt(Record& record, esp_err_t error) {
    record.info.state = JobState::Stopped;
    record.info.next_due_us = 0; record.info.next_due_utc = 0; record.info.awaiting_clock = false;
    record.info.last_error = error;
    record.queued = false;
    ++record.generation;
    xEventGroupSetBits(record.events, stop_bit | (record.running ? 0 : idle_bit));
}

bool Scheduler::arm(Record& record, std::uint64_t monotonic, std::int64_t utc) {
    auto& info = record.info;
    info.next_due_us = 0; info.next_due_utc = 0; info.awaiting_clock = false;
    if (info.schedule.kind == ScheduleKind::Interval) {
        if (monotonic > forever - info.schedule.interval_us) return false;
        info.next_due_us = monotonic + info.schedule.interval_us;
        return true;
    }
    if (!clock_valid(utc)) { info.awaiting_clock = true; return true; }
    if (!record.anchor_utc) record.anchor_utc = utc;
    return next_calendar(info.schedule, std::max(utc, record.calendar_watermark), record.anchor_utc, info.next_due_utc);
}

esp_err_t Scheduler::schedule(const JobOptions& options, const Schedule& rule,
                              JobFunction callback, void* argument, JobId& id) {
    id = invalid_job_id;
    if (!options.name || !*options.name || !callback || !rule.valid()) return ESP_ERR_INVALID_ARG;
    std::size_t length = 0;
    while (length < job_name_size && options.name[length]) ++length;
    if (length == job_name_size) return ESP_ERR_INVALID_ARG;
    Lock lock(mutex_);
    if (!started_) return ESP_ERR_INVALID_STATE;
    if (!next_id_) return ESP_ERR_INVALID_STATE;
    Record* available = nullptr;
    for (auto& record : records_) if (!record.info.id) { available = &record; break; }
    if (!available) return ESP_ERR_NO_MEM;
    auto& record = *available;
    record.info = {};
    record.info.schedule = rule;
    record.callback = callback; record.argument = argument;
    record.queued = record.running = false;
    record.anchor_utc = record.calendar_watermark = 0;
    record.active_worker = nullptr;
    if (!arm(record, monotonic_now(), utc_now())) {
        record.callback = nullptr; record.argument = nullptr;
        return ESP_ERR_INVALID_ARG;
    }
    record.info.id = next_id_++;
    std::memcpy(record.info.name, options.name, length + 1);
    record.info.state = options.start_paused ? JobState::Paused : JobState::Scheduled;
    ++record.generation;
    xEventGroupClearBits(record.events, stop_bit | pause_bit | idle_bit);
    xEventGroupSetBits(record.events, idle_bit | (options.start_paused ? pause_bit : 0));
    id = record.info.id;
    wake();
    return ESP_OK;
}

#define ESPOS_CRON_INTERVAL_API(name, unit) \
esp_err_t Scheduler::name(const JobOptions& options, std::uint64_t n, JobFunction fn, void* arg, JobId& id) { \
    return schedule(options, Schedule::interval(n, IntervalUnit::unit), fn, arg, id); \
}
ESPOS_CRON_INTERVAL_API(every_seconds, Seconds)
ESPOS_CRON_INTERVAL_API(every_minutes, Minutes)
ESPOS_CRON_INTERVAL_API(every_hours, Hours)
ESPOS_CRON_INTERVAL_API(every_days, Days)
ESPOS_CRON_INTERVAL_API(every_weeks, Weeks)
#undef ESPOS_CRON_INTERVAL_API

esp_err_t Scheduler::pause(JobId id) {
    Lock lock(mutex_);
    auto* record = find(id);
    if (!record) return ESP_ERR_NOT_FOUND;
    if (record->info.state == JobState::Stopped) return ESP_ERR_INVALID_STATE;
    record->info.state = JobState::Paused;
    record->queued = false;
    ++record->generation;
    xEventGroupSetBits(record->events, pause_bit | (record->running ? 0 : idle_bit));
    wake();
    return ESP_OK;
}

esp_err_t Scheduler::resume(JobId id) {
    Lock lock(mutex_);
    auto* record = find(id);
    if (!record) return ESP_ERR_NOT_FOUND;
    if (record->info.state != JobState::Paused) return ESP_ERR_INVALID_STATE;
    if (!arm(*record, monotonic_now(), utc_now())) return ESP_ERR_INVALID_ARG;
    record->info.state = record->running ? JobState::Running : JobState::Scheduled;
    xEventGroupClearBits(record->events, pause_bit);
    wake();
    return ESP_OK;
}

esp_err_t Scheduler::stop(JobId id) {
    Lock lock(mutex_);
    auto* record = find(id);
    if (!record) return ESP_ERR_NOT_FOUND;
    halt(*record, record->info.last_error);
    wake();
    return ESP_OK;
}

esp_err_t Scheduler::wait_idle(JobId id, TickType_t timeout) {
    Record* record;
    {
        Lock lock(mutex_);
        record = find(id);
        if (!record) return ESP_ERR_NOT_FOUND;
        if (record->running && record->active_worker == xTaskGetCurrentTaskHandle()) return ESP_ERR_INVALID_STATE;
        if (!record->running && !record->queued) return ESP_OK;
        if (timeout) {
            const auto caller = xTaskGetCurrentTaskHandle();
            for (const auto& worker : workers_) if (worker.handle == caller) return ESP_ERR_INVALID_STATE;
        }
        ++record->waiters;
    }
    const auto bits = xEventGroupWaitBits(record->events, idle_bit, pdFALSE, pdTRUE, timeout);
    {
        Lock lock(mutex_);
        --record->waiters;
        // The event bit describes the moment it was signalled. Recheck under
        // lock if the caller did not pause/stop and another invocation began.
        if ((bits & idle_bit) && !record->running && !record->queued) return ESP_OK;
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t Scheduler::remove(JobId id) {
    Lock lock(mutex_);
    auto* record = find(id);
    if (!record) return ESP_ERR_NOT_FOUND;
    if (record->info.state != JobState::Stopped || record->running || record->queued || record->waiters)
        return ESP_ERR_INVALID_STATE;
    record->info = {};
    record->callback = nullptr; record->argument = nullptr;
    ++record->generation;
    return ESP_OK;
}

esp_err_t Scheduler::get_info(JobId id, JobInfo& output) const {
    Lock lock(mutex_);
    const auto* record = find(id);
    if (!record) return ESP_ERR_NOT_FOUND;
    output = record->info;
    return ESP_OK;
}
std::size_t Scheduler::snapshot(JobInfo* output, std::size_t output_capacity) const {
    Lock lock(mutex_);
    std::size_t count = 0;
    for (const auto& record : records_) if (record.info.id) {
        if (output && count < output_capacity) output[count] = record.info;
        ++count;
    }
    return count;
}

void Scheduler::dispatch_entry(void* argument) { static_cast<Scheduler*>(argument)->dispatch(); }
void Scheduler::worker_entry(void* argument) { static_cast<Worker*>(argument)->owner->work(); }

void Scheduler::dispatch() {
    {
        Lock lock(mutex_);
        observed_core_ = xPortGetCoreID();
        observed_priority_ = uxTaskPriorityGet(nullptr);
    }
    ESP_LOGI("cron", "ESPOS_CRON_READY core=%d priority=%u workers=%u capacity=%u",
        static_cast<int>(observed_core_), static_cast<unsigned>(observed_priority_),
        CONFIG_ESPOS_CRON_WORKERS, CONFIG_ESPOS_CRON_CAPACITY);
    for (;;) {
        const auto monotonic = monotonic_now();
        std::uint32_t utc_fraction = 0;
        const auto utc = utc_now(&utc_fraction);
        std::uint64_t wait_us = forever;
        {
            Lock lock(mutex_);
            for (auto& record : records_) {
                auto& info = record.info;
                if (!info.id || info.state == JobState::Paused || info.state == JobState::Stopped) continue;
                bool due = false;
                std::uint64_t missed = 0;
                if (info.schedule.kind == ScheduleKind::Interval) {
                    due = info.next_due_us <= monotonic;
                    if (due && !next_interval(info.next_due_us, monotonic, info.schedule.interval_us, info.next_due_us, missed)) {
                        halt(record, ESP_ERR_INVALID_STATE);
                        continue;
                    }
                    wait_us = std::min(wait_us, info.next_due_us - monotonic);
                } else {
                    wait_us = std::min(wait_us, static_cast<std::uint64_t>(CONFIG_ESPOS_CRON_CLOCK_CHECK_MS) * 1000);
                    if (!clock_valid(utc)) { info.awaiting_clock = true; continue; }
                    if (info.awaiting_clock || !info.next_due_utc) {
                        if (!arm(record, monotonic, utc)) {
                            halt(record, ESP_ERR_NOT_FOUND);
                        }
                        continue;
                    }
                    due = info.next_due_utc <= utc;
                    if (due) {
                        record.calendar_watermark = std::max(utc, record.calendar_watermark);
                        if (!next_calendar(info.schedule, record.calendar_watermark, record.anchor_utc, info.next_due_utc)) {
                            halt(record, ESP_ERR_NOT_FOUND);
                            continue;
                        }
                    }
                    const auto seconds = static_cast<std::uint64_t>(info.next_due_utc - utc);
                    wait_us = std::min(wait_us, seconds * 1000000 - utc_fraction);
                }
                if (!due) continue;
                add_saturated(info.skipped_runs, missed);
                if (record.running || record.queued) { add_saturated(info.skipped_runs, 1); continue; }
                record.queued = true;
                info.state = JobState::Queued;
                xEventGroupClearBits(record.events, idle_bit);
                const Work work{info.id, record.generation};
                if (xQueueSend(queue_, &work, 0) != pdTRUE) {
                    record.queued = false; info.state = JobState::Scheduled;
                    info.last_error = ESP_ERR_NO_MEM;
                    add_saturated(info.skipped_runs, 1);
                    xEventGroupSetBits(record.events, idle_bit);
                } else info.last_error = ESP_OK;
            }
        }
        ulTaskNotifyTake(pdTRUE, wait_ticks(wait_us));
    }
}

void Scheduler::work() {
    Work work{};
    for (;;) {
        if (xQueueReceive(queue_, &work, portMAX_DELAY) != pdTRUE) continue;
        Record* record;
        JobFunction callback;
        void* argument;
        {
            Lock lock(mutex_);
            record = find(work.id);
            if (!record || record->generation != work.generation || !record->queued || record->running ||
                record->info.state != JobState::Queued) continue;
            record->queued = false; record->running = true;
            record->info.state = JobState::Running;
            record->info.callback_running = true;
            record->active_worker = xTaskGetCurrentTaskHandle();
            callback = record->callback; argument = record->argument;
            record->info.last_start_us = monotonic_now(); record->info.last_start_utc = utc_now();
        }
        JobContext context(work.id, record->events);
        const bool invoke = !context.stop_requested() && !context.pause_requested();
        if (invoke) callback(context, argument);
        {
            Lock lock(mutex_);
            record->running = false; record->active_worker = nullptr;
            record->info.callback_running = false;
            record->info.last_finish_us = monotonic_now();
            if (invoke) add_saturated(record->info.runs, 1);
            if (record->info.state == JobState::Running) record->info.state = JobState::Scheduled;
            xEventGroupSetBits(record->events, idle_bit);
        }
        wake();
    }
}
}
