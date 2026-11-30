#include "espos/CronSchedule.h"

#include <cstdlib>
#include <ctime>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace espos::cron;
namespace {
unsigned checks = 0;
#define CHECK(value) do { ++checks; if (!(value)) throw std::runtime_error("line " + std::to_string(__LINE__) + ": " #value); } while (false)

std::int64_t utc(int year, int month, int day, int hour = 0, int minute = 0, int second = 0) {
    std::tm value{};
    value.tm_year = year - 1900; value.tm_mon = month - 1; value.tm_mday = day;
    value.tm_hour = hour; value.tm_min = minute; value.tm_sec = second;
#ifdef _WIN32
    return _mkgmtime64(&value);
#else
    return timegm(&value);
#endif
}

std::tm breakdown(std::int64_t seconds) {
    std::tm result{};
#ifdef _WIN32
    const __time64_t value = seconds;
    if (_gmtime64_s(&result, &value)) throw std::runtime_error("UTC oracle rejected test timestamp");
#else
    const std::time_t value = seconds;
    if (!gmtime_r(&value, &result)) throw std::runtime_error("UTC oracle rejected test timestamp");
#endif
    return result;
}

void expect(const Schedule& rule, std::int64_t after, std::int64_t anchor, std::int64_t expected) {
    std::int64_t next = -1;
    CHECK(rule.valid());
    CHECK(next_calendar(rule, after, anchor, next));
    CHECK(next == expected);
    CHECK(next > after && next >= anchor);
}

void factories() {
    CHECK(!Schedule{}.valid());
    constexpr IntervalUnit units[] = {IntervalUnit::Seconds, IntervalUnit::Minutes,
        IntervalUnit::Hours, IntervalUnit::Days, IntervalUnit::Weeks};
    constexpr std::uint64_t seconds[] = {1,60,3600,86400,604800};
    for (unsigned i = 0; i < 5; ++i) {
        auto rule = Schedule::interval(7, units[i]);
        CHECK(rule.valid()); CHECK(rule.kind == ScheduleKind::Interval);
        CHECK(rule.interval_us == seconds[i] * 7000000);
        CHECK(!Schedule::interval(0, units[i]).valid());
        CHECK(!Schedule::interval(std::numeric_limits<std::uint64_t>::max(), units[i]).valid());
        const auto largest = std::numeric_limits<std::uint64_t>::max() / (seconds[i] * 1000000);
        CHECK(Schedule::interval(largest, units[i]).valid());
        CHECK(!Schedule::interval(largest + 1, units[i]).valid());
    }
    CHECK(!Schedule::interval(1,static_cast<IntervalUnit>(255)).valid());
    CHECK(Schedule::weekly(0).valid()); CHECK(Schedule::weekly(6,23,59,59).valid());
    CHECK(!Schedule::weekly(7).valid()); CHECK(!Schedule::weekly(256).valid());
    CHECK(!Schedule::weekly(0,256).valid()); CHECK(!Schedule::weekly(0,24).valid());
    CHECK(!Schedule::weekly(0,0,60).valid()); CHECK(!Schedule::weekly(0,0,0,60).valid());
    CHECK(!Schedule::weekly(0,0,0,0,0).valid());
    CHECK(Schedule::monthly(1).valid()); CHECK(Schedule::monthly(31,23,59,59).valid());
    CHECK(!Schedule::monthly(0).valid()); CHECK(!Schedule::monthly(32).valid());
    CHECK(!Schedule::monthly(257).valid()); CHECK(!Schedule::monthly(1,24).valid());
    CHECK(!Schedule::monthly(1,0,60).valid()); CHECK(!Schedule::monthly(1,0,0,60).valid());
    CHECK(!Schedule::monthly(1,0,0,0,0).valid());
    auto invalid = Schedule::weekly(0); invalid.kind = static_cast<ScheduleKind>(255);
    CHECK(!invalid.valid());
}

void intervals() {
    std::uint64_t next, skipped;
    CHECK(next_interval(10,10,5,next,skipped)); CHECK(next==15 && skipped==0);
    CHECK(next_interval(10,26,5,next,skipped)); CHECK(next==30 && skipped==3);
    CHECK(next_interval(10,25,5,next,skipped)); CHECK(next==30 && skipped==3);
    CHECK(next_interval(50,10,5,next,skipped)); CHECK(next==50 && skipped==0);
    CHECK(!next_interval(50,10,0,next,skipped)); CHECK(next==0 && skipped==0);
    const auto max = std::numeric_limits<std::uint64_t>::max();
    CHECK(next_interval(max-100,max-1,100,next,skipped)); CHECK(next==max && skipped==0);
    CHECK(!next_interval(max,max,1,next,skipped)); CHECK(next==0 && skipped==0);
    CHECK(!next_interval(0,max,1,next,skipped)); CHECK(next==0 && skipped==max);
    CHECK(!next_interval(max-100,max-100,101,next,skipped)); CHECK(next==0);
    CHECK(next_interval(0,0,max,next,skipped)); CHECK(next==max && skipped==0);
    CHECK(!next_interval(1,2,max,next,skipped)); CHECK(next==0);

    // Brute-force small schedules as an independent oracle for phase/skip math.
    std::uint32_t random = 0x12a4c60;
    for (unsigned i = 0; i < 5000; ++i) {
        random = random * 1664525u + 1013904223u;
        const std::uint64_t previous = random % 10000;
        random = random * 1664525u + 1013904223u;
        const std::uint64_t now = random % 100000;
        random = random * 1664525u + 1013904223u;
        const std::uint64_t period = random % 1000 + 1;
        auto oracle = previous; std::uint64_t oracle_skipped = 0;
        if (oracle <= now) { oracle += period; while (oracle <= now) { oracle += period; ++oracle_skipped; } }
        CHECK(next_interval(previous,now,period,next,skipped));
        CHECK(next==oracle && skipped==oracle_skipped);
    }
}

void weekly() {
    auto anchor = utc(2024,1,3,12,30);
    expect(Schedule::weekly(0),anchor,anchor,utc(2024,1,7));
    expect(Schedule::weekly(0),utc(2024,1,7),anchor,utc(2024,1,14));
    expect(Schedule::weekly(6,23,59,59),utc(2021,12,31),utc(2021,1,1),utc(2022,1,1,23,59,59));
    expect(Schedule::weekly(1,9),utc(2024,1,8,8,59,59),anchor,utc(2024,1,8,9));
    expect(Schedule::weekly(1,9),utc(2024,1,8,9),anchor,utc(2024,1,15,9));
    anchor=utc(2024,1,4); // Thursday in Sunday-started week 2023-12-31.
    expect(Schedule::weekly(3,0,0,0,2),anchor,anchor,utc(2024,1,17));
    expect(Schedule::weekly(3,0,0,0,2),utc(2024,1,22),anchor,utc(2024,1,31));
    expect(Schedule::weekly(0),utc(2024,1,6),utc(2024,1,7),utc(2024,1,7));

    for (unsigned period=1;period<=6;++period) for(unsigned weekday=0;weekday<7;++weekday) {
        const auto base=utc(2024,5,9,12); const auto tm=breakdown(base);
        const auto anchor_week=base-base%86400-static_cast<std::int64_t>(tm.tm_wday)*86400;
        for(int offset=0;offset<80;offset+=3) {
            const auto after=base+offset*86400;
            auto day=after-after%86400;
            std::int64_t oracle=0;
            for(unsigned trial=0;trial<=period*7+1;++trial,day+=86400) {
                const auto date=breakdown(day);
                const auto week=day-static_cast<std::int64_t>(date.tm_wday)*86400;
                const auto candidate=day+13*3600+17*60+42;
                if(date.tm_wday==static_cast<int>(weekday)&&((week-anchor_week)/604800)%period==0&&candidate>after) {oracle=candidate;break;}
            }
            CHECK(oracle!=0);
            expect(Schedule::weekly(weekday,13,17,42,period),after,base,oracle);
        }
    }
}

void monthly() {
    auto anchor=utc(2024,1,1);
    expect(Schedule::monthly(31),utc(2024,1,30),anchor,utc(2024,1,31));
    expect(Schedule::monthly(31),utc(2024,1,31),anchor,utc(2024,3,31));
    expect(Schedule::monthly(29),utc(2024,1,31),anchor,utc(2024,2,29));
    expect(Schedule::monthly(29),utc(2025,2,28),anchor,utc(2025,3,29));
    anchor=utc(2024,2,28);
    expect(Schedule::monthly(29,0,0,0,12),anchor,anchor,utc(2024,2,29));
    expect(Schedule::monthly(29,0,0,0,12),utc(2024,3,1),anchor,utc(2028,2,29));
    expect(Schedule::monthly(29,0,0,0,12),utc(2096,2,29),anchor,utc(2104,2,29));
    anchor=utc(2024,1,10);
    expect(Schedule::monthly(15,8,0,0,3),anchor,anchor,utc(2024,1,15,8));
    expect(Schedule::monthly(15,8,0,0,3),utc(2024,1,16),anchor,utc(2024,4,15,8));
    expect(Schedule::monthly(31,0,0,0,3),utc(2024,1,31),anchor,utc(2024,7,31));
    expect(Schedule::monthly(1,0,0,0,4800),utc(2024,1,2),anchor,utc(2424,1,1));
    expect(Schedule::monthly(1),utc(2024,1,1),utc(2024,2,1),utc(2024,2,1));
    std::int64_t next=123;
    CHECK(!next_calendar(Schedule::monthly(31,0,0,0,12),utc(2024,4,1),utc(2024,4,1),next)); CHECK(next==0);
    CHECK(!next_calendar(Schedule::monthly(30,0,0,0,12),utc(2024,2,1),utc(2024,2,1),next));
    CHECK(!next_calendar(Schedule::monthly(29,0,0,0,48),utc(2021,2,1),utc(2021,2,1),next));
    CHECK(!next_calendar(Schedule::monthly(29,0,0,0,4800),utc(2100,2,1),utc(2100,2,1),next));

    // libc's UTC breakdown validates every day around the leap/century boundary.
    for(unsigned period=1;period<=15;++period) for(unsigned dom : {1u,28u,29u,30u,31u}) {
        anchor=utc(2099,1,17,12);
        for(unsigned offset=0;offset<900;offset+=37) {
            const auto after=anchor+offset*86400;
            auto day=after-after%86400; std::int64_t oracle=0;
            for(unsigned trial=0;trial<4000;++trial,day+=86400) {
                const auto date=breakdown(day);
                const auto index=(date.tm_year+1900-2099)*12+date.tm_mon;
                const auto candidate=day+23*3600+59*60+59;
                if(date.tm_mday==static_cast<int>(dom)&&index%static_cast<int>(period)==0&&candidate>after){oracle=candidate;break;}
            }
            std::int64_t actual=0;
            const bool found=next_calendar(Schedule::monthly(dom,23,59,59,period),after,anchor,actual);
            if(oracle) {CHECK(found);CHECK(actual==oracle);} else CHECK(!found);
        }
    }
}

void invalid_clocks_and_limits() {
    std::int64_t next=123;
    const auto rule=Schedule::weekly(0);
    CHECK(!next_calendar(rule,0,minimum_calendar_utc,next)); CHECK(next==0);
    CHECK(!next_calendar(rule,minimum_calendar_utc,0,next));
    CHECK(!next_calendar(rule,-1,-1,next));
    CHECK(!next_calendar(rule,maximum_calendar_utc,minimum_calendar_utc,next));
    CHECK(!next_calendar(rule,std::numeric_limits<std::int64_t>::max(),minimum_calendar_utc,next));
    CHECK(!next_calendar(rule,minimum_calendar_utc,std::numeric_limits<std::int64_t>::max(),next));
    CHECK(!next_calendar(Schedule{},minimum_calendar_utc,minimum_calendar_utc,next));
    CHECK(!next_calendar(Schedule::interval(1,IntervalUnit::Days),minimum_calendar_utc,minimum_calendar_utc,next));
    expect(Schedule::monthly(31,23,59,59),maximum_calendar_utc-1,minimum_calendar_utc,maximum_calendar_utc);
    expect(Schedule::weekly(5,23,59,59),maximum_calendar_utc-1,minimum_calendar_utc,maximum_calendar_utc);
    CHECK(!next_calendar(Schedule::weekly(0,0,0,0,std::numeric_limits<std::uint32_t>::max()),utc(2024,1,7),minimum_calendar_utc,next));
}
}

int main() {
    try {
        factories();intervals();weekly();monthly();invalid_clocks_and_limits();
        std::cout << "Cron schedule: " << checks << " checks passed\n";
        return EXIT_SUCCESS;
    } catch(const std::exception& error) {
        std::cerr << "Cron schedule test failed: " << error.what() << '\n'; return EXIT_FAILURE;
    }
}
