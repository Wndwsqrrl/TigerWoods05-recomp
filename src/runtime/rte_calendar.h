// Real Time Event dates for years the disc's calendar does not cover.
//
// The game's table gives every event a date for 2004-2007 only. Later years
// are worked out here from what each event is: moon phases, eclipses, Easter,
// Chinese New Year, Hanukkah, the weekday holidays, and otherwise the month
// and day the disc used most.
//
// A date is the game's day number: days since 1899-12-30 (0 = no date).
#pragma once
#include <array>
#include <cstdint>

namespace tw05::rte {

constexpr int kEvents = 141;       // records in the table
constexpr int kDataYears = 4;      // 2004..2007
constexpr int kFirstDataYear = 2004;

struct Event {
    uint32_t id;                                  // record +0x54: the kind of event
    std::array<uint16_t, kDataYears> day;         // the disc's dates
};

using Table = std::array<Event, kEvents>;
using YearDays = std::array<uint16_t, kEvents>;   // one year's date per record

// Every record's date in `year`, worked out from the rules (the disc's own
// years included, which is how the rules are checked).
YearDays compute_year(const Table &table, int year);

// The calendar year and the day number of the local date `y-m-d`.
int year_of(int day);
int day_number(int y, int m, int d);

}  // namespace tw05::rte
