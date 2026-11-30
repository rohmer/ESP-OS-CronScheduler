#include "espos/CronSchedule.h"

#include <algorithm>
#include <limits>
#include <numeric>

namespace espos::cron {
namespace {
constexpr std::int64_t seconds_per_day = 86400;

bool leap(int year) noexcept {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

unsigned days_in_month(int year, unsigned month) noexcept {
    constexpr unsigned lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return lengths[month - 1] + (month == 2 && leap(year) ? 1u : 0u);
}

// Gregorian civil dates, expressed through 400-year eras, with 1970-01-01=0.
// All callers keep years in 2020..9999, avoiding signed-era edge cases.
std::int64_t civil_days(int year, unsigned month, unsigned day) noexcept {
    year -= month <= 2;
    const int era = year / 400;
    const unsigned year_of_era = static_cast<unsigned>(year - era * 400);
    const unsigned march_month = month > 2 ? month - 3 : month + 9;
    const unsigned day_of_year = (153 * march_month + 2) / 5 + day - 1;
    const unsigned day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return static_cast<std::int64_t>(era) * 146097 + day_of_era - 719468;
}

void civil_date(std::int64_t days, int& year, unsigned& month) noexcept {
    const std::int64_t shifted = days + 719468;
    const std::int64_t era = shifted / 146097;
    const unsigned day_of_era = static_cast<unsigned>(shifted - era * 146097);
    const unsigned year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    year = static_cast<int>(year_of_era + era * 400);
    const unsigned day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    const unsigned march_month = (5 * day_of_year + 2) / 153;
    month = march_month < 10 ? march_month + 3 : march_month - 9;
    year += month <= 2;
}

bool valid_time(unsigned hour, unsigned minute, unsigned second) noexcept {
    return hour < 24 && minute < 60 && second < 60;
}

std::int64_t time_of_day(const Schedule& rule) noexcept {
    return static_cast<std::int64_t>(rule.hour) * 3600 + rule.minute * 60 + rule.second;
}

bool next_week(const Schedule& rule, std::int64_t threshold,
               std::int64_t anchor, std::int64_t& result) noexcept {
    const auto anchor_day = anchor / seconds_per_day;
    const auto anchor_week = anchor_day - (anchor_day + 4) % 7;
    const auto current_day = threshold / seconds_per_day;
    auto current_week = current_day - (current_day + 4) % 7;
    current_week = std::max(current_week, anchor_week);
    const auto week_index = (current_week - anchor_week) / 7;
    const auto remaining = week_index % rule.every;
    if (remaining) current_week += (rule.every - remaining) * 7;
    auto candidate = (current_week + rule.weekday) * seconds_per_day + time_of_day(rule);
    if (candidate <= threshold || candidate < anchor)
        candidate += static_cast<std::int64_t>(rule.every) * 7 * seconds_per_day;
    if (candidate > maximum_calendar_utc) return false;
    result = candidate;
    return true;
}

bool next_month(const Schedule& rule, std::int64_t threshold,
                std::int64_t anchor, std::int64_t& result) noexcept {
    int anchor_year, current_year;
    unsigned anchor_month, current_month;
    civil_date(anchor / seconds_per_day, anchor_year, anchor_month);
    civil_date(threshold / seconds_per_day, current_year, current_month);
    const auto anchor_index = static_cast<std::int64_t>(anchor_year) * 12 + anchor_month - 1;
    auto index = std::max(anchor_index, static_cast<std::int64_t>(current_year) * 12 + current_month - 1);
    const auto remaining = (index - anchor_index) % rule.every;
    if (remaining) index += rule.every - remaining;

    // Gregorian dates repeat after 4800 months. No rule needs an unbounded
    // search: repeat the reachable calendar phase at most once.
    const unsigned calendar_cycle = 4800 / std::gcd(rule.every, 4800u);
    const unsigned month_cycle = 12 / std::gcd(rule.every, 12u);
    bool found_valid_month = false;
    for (unsigned attempt = 0; attempt <= calendar_cycle && index < 120000; ++attempt) {
        const int year = static_cast<int>(index / 12);
        const unsigned month = static_cast<unsigned>(index % 12) + 1;
        if (rule.day_of_month <= days_in_month(year, month)) {
            found_valid_month = true;
            const auto candidate = civil_days(year, month, rule.day_of_month) * seconds_per_day + time_of_day(rule);
            if (candidate > threshold && candidate >= anchor) {
                result = candidate;
                return true;
            }
        }
        // For days 30/31, leap-year state cannot make an invalid month valid.
        if (rule.day_of_month >= 30 && !found_valid_month && attempt + 1 >= month_cycle) return false;
        index += rule.every;
    }
    return false;
}
}

Schedule Schedule::interval(std::uint64_t count, IntervalUnit unit) noexcept {
    std::uint64_t seconds;
    switch (unit) {
    case IntervalUnit::Seconds: seconds = 1; break;
    case IntervalUnit::Minutes: seconds = 60; break;
    case IntervalUnit::Hours: seconds = 3600; break;
    case IntervalUnit::Days: seconds = 86400; break;
    case IntervalUnit::Weeks: seconds = 604800; break;
    default: return {};
    }
    const auto multiplier = seconds * 1000000;
    if (!count || count > std::numeric_limits<std::uint64_t>::max() / multiplier) return {};
    Schedule rule;
    rule.interval_us = count * multiplier;
    return rule;
}

Schedule Schedule::weekly(unsigned weekday, unsigned hour, unsigned minute,
                          unsigned second, std::uint32_t every_weeks) noexcept {
    if (weekday > 6 || !valid_time(hour, minute, second) || !every_weeks) return {};
    Schedule rule;
    rule.kind = ScheduleKind::Weekly;
    rule.weekday = static_cast<std::uint8_t>(weekday);
    rule.hour = static_cast<std::uint8_t>(hour);
    rule.minute = static_cast<std::uint8_t>(minute);
    rule.second = static_cast<std::uint8_t>(second);
    rule.every = every_weeks;
    return rule;
}

Schedule Schedule::monthly(unsigned day, unsigned hour, unsigned minute,
                           unsigned second, std::uint32_t every_months) noexcept {
    if (day < 1 || day > 31 || !valid_time(hour, minute, second) || !every_months) return {};
    Schedule rule;
    rule.kind = ScheduleKind::Monthly;
    rule.day_of_month = static_cast<std::uint8_t>(day);
    rule.hour = static_cast<std::uint8_t>(hour);
    rule.minute = static_cast<std::uint8_t>(minute);
    rule.second = static_cast<std::uint8_t>(second);
    rule.every = every_months;
    return rule;
}

bool Schedule::valid() const noexcept {
    switch (kind) {
    case ScheduleKind::Interval: return interval_us != 0;
    case ScheduleKind::Weekly:
        return every && weekday < 7 && valid_time(hour, minute, second);
    case ScheduleKind::Monthly:
        return every && day_of_month >= 1 && day_of_month <= 31 && valid_time(hour, minute, second);
    }
    return false;
}

bool next_calendar(const Schedule& schedule, std::int64_t after_utc,
                   std::int64_t anchor_utc, std::int64_t& next_utc) noexcept {
    next_utc = 0;
    if (!schedule.valid() || schedule.kind == ScheduleKind::Interval ||
        after_utc < minimum_calendar_utc || after_utc >= maximum_calendar_utc ||
        anchor_utc < minimum_calendar_utc || anchor_utc > maximum_calendar_utc) return false;
    const auto threshold = std::max(after_utc, anchor_utc - 1);
    return schedule.kind == ScheduleKind::Weekly
        ? next_week(schedule, threshold, anchor_utc, next_utc)
        : next_month(schedule, threshold, anchor_utc, next_utc);
}

bool next_interval(std::uint64_t previous_due_us, std::uint64_t now_us,
                   std::uint64_t period_us, std::uint64_t& next_due_us,
                   std::uint64_t& skipped) noexcept {
    next_due_us = skipped = 0;
    if (!period_us) return false;
    if (previous_due_us > now_us) { next_due_us = previous_due_us; return true; }
    const auto elapsed = now_us - previous_due_us;
    skipped = elapsed / period_us;
    const auto remaining = period_us - elapsed % period_us;
    if (now_us > std::numeric_limits<std::uint64_t>::max() - remaining) return false;
    next_due_us = now_us + remaining;
    return true;
}

} // namespace espos::cron
