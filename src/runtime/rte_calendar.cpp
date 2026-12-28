#include "rte_calendar.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace tw05::rte {
namespace {

// Record ids (record +0x54) of the events that move between years.
enum : uint32_t {
    kChineseNewYear = 5, kNewMoon = 6, kFullMoon = 7, kPresidentsDay = 13, kMardiGras = 15,
    kEaster = 21, kLunarEclipse = 22, kSolarEclipse = 23, kArborDay = 31, kMothersDay = 36,
    kMemorialDay = 40, kFathersDay = 46, kLaborDay = 64, kColumbusDay = 71, kThanksgiving = 82,
    kHanukkah = 85,
};

// ---- civil calendar (Howard Hinnant's algorithms, days since 1970-01-01) ----
constexpr int kEpoch = 25569;   // day number of 1970-01-01

}  // namespace

int day_number(int y, int m, int d) {
    y -= m <= 2;
    const int era = y / 400, yoe = y - era * 400;
    const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468 + kEpoch;
}

namespace {

struct Date { int y, m, d; };

Date civil(int day) {
    const int z = day - kEpoch + 719468, era = z / 146097, doe = z - era * 146097;
    const int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int mp = (5 * doy + 2) / 153;
    const int d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9);
    return {yoe + era * 400 + (m <= 2), m, d};
}

int weekday(int day) { return (day + 6) % 7; }   // 0 = Sunday (1899-12-30 was a Saturday)

// The nth (1-based) `wd` of a month; n = 0 is the last one.
int nth_weekday(int y, int m, int wd, int n) {
    if (n) {
        const int first = day_number(y, m, 1);
        return first + (wd - weekday(first) + 7) % 7 + 7 * (n - 1);
    }
    const int last = day_number(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, 1) - 1;
    return last - (weekday(last) - wd + 7) % 7;
}

int easter(int y) {   // Gregorian computus
    const int a = y % 19, b = y / 100, c = y % 100, h = (19 * a + b - b / 4 - (b - (b + 8) / 25 + 1) / 3 + 15) % 30;
    const int l = (32 + 2 * (b % 4) + 2 * (c / 4) - h - c % 4) % 7, m = (a + 11 * h + 22 * l) / 451;
    return day_number(y, (h + l - 7 * m + 114) / 31, (h + l - 7 * m + 114) % 31 + 1);
}

// First day of Hanukkah (25 Kislev), by day: the Hebrew calendar's new-year
// rules (Dershowitz & Reingold).
int hanukkah(int y) {
    auto elapsed = [](long long hy) {
        const long long months = (235 * hy - 234) / 19, parts = 12084 + 13753 * months;
        const long long d = 29 * months + parts / 25920;
        return (3 * (d + 1)) % 7 < 3 ? d + 1 : d;
    };
    auto new_year = [&](long long hy) {
        const long long p = elapsed(hy - 1), c = elapsed(hy), n = elapsed(hy + 1);
        return c + (n - c == 356 ? 2 : c - p == 382 ? 1 : 0);
    };
    const long long hy = y + 3761, start = new_year(hy), length = new_year(hy + 1) - start;
    // 25 Kislev: Tishri (30), Heshvan (29, or 30 in a "complete" year), 24 more days.
    const long long offset = 30 + (length % 10 == 5 ? 30 : 29) + 24;
    // Anchor the day count on a known date: Hanukkah 2005 began on 26 December.
    const long long anchor_start = new_year(2005 + 3761), anchor_length = new_year(2006 + 3761) - anchor_start;
    const long long anchor = anchor_start + 30 + (anchor_length % 10 == 5 ? 30 : 29) + 24;
    return day_number(2005, 12, 26) + static_cast<int>(start + offset - anchor);
}

// ---- moon (Meeus, Astronomical Algorithms, chapters 49 and 54) ----
constexpr double kRad = 3.14159265358979323846 / 180.0;

struct Phase {
    double jde;                  // the phase (or greatest eclipse), terrestrial time
    bool eclipse, umbral;        // lunar: any shadow / the dark inner one
};

// k: lunation number from the new moon of 6 January 2000; .5 = full moon.
Phase phase(double k) {
    const bool full = std::fabs(k - std::floor(k) - 0.5) < 0.25;
    const double T = k / 1236.85, T2 = T * T;
    double jde = 2451550.09766 + 29.530588861 * k + 0.00015437 * T2;
    const double E = 1 - 0.002516 * T - 0.0000074 * T2;
    const double M = (2.5534 + 29.10535670 * k - 0.0000014 * T2) * kRad;
    const double Mp = (201.5643 + 385.81693528 * k + 0.0107582 * T2) * kRad;
    const double F = (160.7108 + 390.67050284 * k - 0.0016118 * T2) * kRad;
    const double Om = (124.7746 - 1.56375588 * k + 0.0020672 * T2) * kRad;
    jde += (full ? -0.40614 : -0.40720) * std::sin(Mp) + (full ? 0.17302 : 0.17241) * E * std::sin(M)
         + (full ? 0.01614 : 0.01608) * std::sin(2 * Mp) + (full ? 0.01043 : 0.01039) * std::sin(2 * F)
         + (full ? 0.00734 : 0.00739) * E * std::sin(Mp - M) - (full ? 0.00515 : 0.00514) * E * std::sin(Mp + M)
         + (full ? 0.00209 : 0.00208) * E * E * std::sin(2 * M) - 0.00111 * std::sin(Mp - 2 * F)
         - 0.00057 * std::sin(Mp + 2 * F) + 0.00056 * E * std::sin(2 * Mp + M) - 0.00042 * std::sin(3 * Mp)
         + 0.00042 * E * std::sin(M + 2 * F) + 0.00038 * E * std::sin(M - 2 * F) - 0.00017 * std::sin(Om);

    Phase out{jde, false, false};
    if (std::fabs(std::sin(F)) > 0.36)
        return out;   // too far from a node for any eclipse
    const double F1 = F - 0.02665 * kRad * std::sin(Om);
    const double P = 0.2070 * E * std::sin(M) + 0.0024 * E * std::sin(2 * M) - 0.0392 * std::sin(Mp)
                   + 0.0116 * std::sin(2 * Mp) - 0.0073 * E * std::sin(Mp + M) + 0.0067 * E * std::sin(Mp - M)
                   + 0.0118 * std::sin(2 * F1);
    const double Q = 5.2207 - 0.0048 * E * std::cos(M) + 0.0020 * E * std::cos(2 * M) - 0.3299 * std::cos(Mp)
                   - 0.0060 * E * std::cos(Mp + M) + 0.0041 * E * std::cos(Mp - M);
    const double W = std::fabs(std::cos(F1));
    const double gamma = (P * std::cos(F1) + Q * std::sin(F1)) * (1 - 0.0048 * W);
    const double u = 0.0059 + 0.0046 * E * std::cos(M) - 0.0182 * std::cos(Mp) + 0.0004 * std::cos(2 * Mp)
                   - 0.0005 * std::cos(M + Mp);
    if (full) {
        out.umbral = (1.0128 - u - std::fabs(gamma)) / 0.5450 > 0;
        out.eclipse = (1.5573 + u - std::fabs(gamma)) / 0.5450 > 0;
    } else {
        out.eclipse = std::fabs(gamma) < 1.5433 + u;
    }
    return out;
}

// The day a moment falls on. The disc dates its moons in universal time;
// about 70 s separates that from the terrestrial time of the formulae.
int local_day(double jde, double hours_east = 0.0) {
    return static_cast<int>(std::floor(jde - 2415018.5 - 70.0 / 86400.0 + hours_east / 24.0));
}

// Every new (or full) moon of a year, in order.
std::vector<Phase> phases(int year, bool full, double hours_east = 0.0) {
    std::vector<Phase> out;
    const double first = std::floor((year - 2000) * 12.3685) - 2;
    for (int i = 0; i < 17; ++i) {
        const Phase p = phase(first + i + (full ? 0.5 : 0.0));
        if (civil(local_day(p.jde, hours_east)).y == year)
            out.push_back(p);
    }
    return out;
}

// The new moon that falls in 21 January .. 20 February, China time.
int chinese_new_year(int year) {
    for (const Phase &p : phases(year, false, 8.0)) {
        const int d = local_day(p.jde, 8.0);
        if (d >= day_number(year, 1, 21) && d <= day_number(year, 2, 20))
            return d;
    }
    return 0;
}

// The month the disc puts a record in (the most common one; ties: latest).
Date usual_date(const Event &e) {
    Date best{0, 0, 0};
    int best_count = 0;
    for (int i = 0; i < kDataYears; ++i) {
        if (!e.day[i]) continue;
        const Date a = civil(e.day[i]);
        int count = 0;
        for (int j = 0; j < kDataYears; ++j) {
            if (!e.day[j]) continue;
            const Date b = civil(e.day[j]);
            count += a.m == b.m && a.d == b.d;
        }
        if (count >= best_count) { best = a; best_count = count; }
    }
    return best;
}

int usual_month(const Event &e) {
    int count[13] = {};
    for (uint16_t d : e.day)
        if (d) ++count[civil(d).m];
    return static_cast<int>(std::max_element(count, count + 13) - count);
}

}  // namespace

int year_of(int day) { return civil(day).y; }

YearDays compute_year(const Table &table, int year) {
    YearDays out{};
    const std::vector<Phase> new_moons = phases(year, false), full_moons = phases(year, true);

    // Eclipses of the year, the clearly visible lunar ones (umbral) first in
    // line for the disc's few eclipse records.
    std::vector<int> lunar, solar;
    for (const Phase &p : full_moons)
        if (p.eclipse && p.umbral) lunar.push_back(local_day(p.jde));
    for (const Phase &p : full_moons)
        if (p.eclipse && !p.umbral) lunar.push_back(local_day(p.jde));
    for (const Phase &p : new_moons)
        if (p.eclipse) solar.push_back(local_day(p.jde));
    size_t lunar_used = 0, solar_used = 0;

    int moon_taken[2][13] = {};   // records already given a moon of that month
    for (int i = 0; i < kEvents; ++i) {
        const Event &e = table[i];
        if (std::all_of(e.day.begin(), e.day.end(), [](uint16_t d) { return d == 0; }))
            continue;
        int day = 0;
        switch (e.id) {
        case kNewMoon:
        case kFullMoon: {
            // A month's first record gets its first moon, a second record the
            // second one (none in most years).
            const bool full = e.id == kFullMoon;
            const int month = usual_month(e), nth = moon_taken[full][month]++;
            int seen = 0;
            for (const Phase &p : full ? full_moons : new_moons) {
                const int d = local_day(p.jde);
                if (civil(d).m == month && seen++ == nth) { day = d; break; }
            }
            break;
        }
        case kLunarEclipse: if (lunar_used < lunar.size()) day = lunar[lunar_used++]; break;
        case kSolarEclipse: if (solar_used < solar.size()) day = solar[solar_used++]; break;
        case kEaster:         day = easter(year); break;
        case kMardiGras:      day = easter(year) - 47; break;
        case kChineseNewYear: day = chinese_new_year(year); break;
        case kHanukkah:       day = hanukkah(year); break;
        case kPresidentsDay:  day = nth_weekday(year, 2, 1, 3); break;
        case kArborDay:       day = nth_weekday(year, 4, 5, 0); break;
        case kMothersDay:     day = nth_weekday(year, 5, 0, 2); break;
        case kMemorialDay:    day = nth_weekday(year, 5, 1, 0); break;
        case kFathersDay:     day = nth_weekday(year, 6, 0, 3); break;
        case kLaborDay:       day = nth_weekday(year, 9, 1, 1); break;
        case kColumbusDay:    day = nth_weekday(year, 10, 1, 2); break;
        case kThanksgiving:   day = nth_weekday(year, 11, 4, 4); break;
        default: {
            const Date u = usual_date(e);
            day = day_number(year, u.m, u.d);
            if (civil(day).m != u.m) day = 0;   // 29 February
            break;
        }
        }
        // Chinese New Year and Easter have a record for each month they can
        // fall in: only the one for this year's month shows.
        if (day && (e.id == kChineseNewYear || e.id == kEaster) && civil(day).m != usual_month(e))
            day = 0;
        out[i] = static_cast<uint16_t>(day > 0 && day <= 0xFFFF ? day : 0);
    }
    return out;
}

}  // namespace tw05::rte
