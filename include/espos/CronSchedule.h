#pragma once

#include <cstdint>

namespace espos::cron {

/// Intervals use elapsed (monotonic) time. A day is exactly 86,400 seconds;
/// a week is exactly seven such days, independent of timezone or clock changes.
enum class IntervalUnit : std::uint8_t { Seconds, Minutes, Hours, Days, Weeks };
enum class ScheduleKind : std::uint8_t { Interval, Weekly, Monthly };

/// A scheduling rule without allocation, callbacks, or operating-system state.
/// Use the factories instead of filling the fields manually. Default
/// construction produces an invalid rule, which the scheduler rejects.
struct Schedule {
    ScheduleKind kind = ScheduleKind::Interval;
    std::uint64_t interval_us = 0;
    std::uint32_t every = 1;       ///< Calendar week/month multiplier, at least 1.
    std::uint8_t weekday = 0;      ///< Weekly: Sunday=0 through Saturday=6.
    std::uint8_t day_of_month = 1; ///< Monthly: 1..31; missing dates are skipped.
    std::uint8_t hour = 0, minute = 0, second = 0; ///< Calendar UTC time of day.

    /// Run every count units of elapsed time. Zero, an unknown unit, and
    /// a duration that cannot fit in uint64_t microseconds return an invalid rule.
    static Schedule interval(std::uint64_t count, IntervalUnit unit) noexcept;
    /// Run at a UTC weekday/time. For every_weeks>1, phase is anchored to
    /// the Sunday-started calendar week containing registration/synchronization.
    static Schedule weekly(unsigned weekday, unsigned hour = 0, unsigned minute = 0,
                           unsigned second = 0, std::uint32_t every_weeks = 1) noexcept;
    /// Run at a UTC day/time every N calendar months, anchored to the
    /// registration/synchronization month. A nonexistent date is skipped,
    /// never clamped to the last day of the month. Some rules have no future
    /// occurrence (for example April 31 every twelve months anchored in April).
    static Schedule monthly(unsigned day, unsigned hour = 0, unsigned minute = 0,
                            unsigned second = 0, std::uint32_t every_months = 1) noexcept;
    bool valid() const noexcept;
};

/// Calendar jobs wait for a plausible Unix clock. This test does
/// not synchronize the clock; ESP-OS/applications supply it, for example by SNTP.
inline constexpr std::int64_t minimum_calendar_utc = 1577836800; // 2020-01-01 UTC
inline constexpr std::int64_t maximum_calendar_utc = 253402300799; // 9999-12-31

/// Find a calendar occurrence strictly after after_utc, and no earlier than
/// anchor_utc. Both inputs and the result are UTC Unix seconds. Calendar phase
/// is anchored to anchor_utc; keep the same anchor for the lifetime of a job.
/// The caller preserves its last calendar deadline across backward clock
/// adjustments and uses a last-run high-water mark when calculating a new one;
/// this stateless function cannot remember which occurrences already ran.
/// Returns false with next_utc=0 for invalid rules, an unset/out-of-range clock,
/// or a rule without an occurrence through year 9999. Does not use TZ or libc's
/// mutable timezone state and never allocates memory.
bool next_calendar(const Schedule& schedule, std::int64_t after_utc,
                   std::int64_t anchor_utc, std::int64_t& next_utc) noexcept;

/// Advance an interval on its original monotonic phase to strictly after now.
/// If previous_due_us is already in the future, it is preserved. For an overdue
/// execution, skipped reports the extra missed occurrences after previous_due;
/// only one callback should be dispatched, without catch-up bursts. Returns
/// false with next_due_us=0 when period_us=0 or the next timestamp would overflow.
bool next_interval(std::uint64_t previous_due_us, std::uint64_t now_us,
                   std::uint64_t period_us, std::uint64_t& next_due_us,
                   std::uint64_t& skipped) noexcept;

} // namespace espos::cron
