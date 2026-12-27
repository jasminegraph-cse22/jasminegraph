/**
Copyright 2026 JasmineGraph Team
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at
    http://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
 */

#include "TemporalDate.h"

#include <cctype>
#include <regex>

namespace {

const char MONTH_PATTERN[] =
    "(january|february|march|april|may|june|july|august|september|october|november|december|"
    "jan|feb|mar|apr|jun|jul|aug|sept|sep|oct|nov|dec)\\.?";

bool isLeapYear(int year) { return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0; }

int daysInMonth(int year, int month) {
    static const int DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return (month == 2 && isLeapYear(year)) ? 29 : DAYS[month - 1];
}

int monthFromName(const std::string& name) {
    static const std::string NAMES[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                        "jul", "aug", "sep", "oct", "nov", "dec"};
    std::string prefix = name.substr(0, 3);
    for (char& c : prefix) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (int i = 0; i < 12; i++) {
        if (NAMES[i] == prefix) return i + 1;
    }
    return 0;
}

bool validYear(int year) { return year >= TemporalDate::MIN_YEAR && year <= TemporalDate::MAX_YEAR; }

std::optional<TemporalDate> makeDay(int year, int month, int day) {
    if (!validYear(year) || month < 1 || month > 12 || day < 1 || day > daysInMonth(year, month)) {
        return std::nullopt;
    }
    int32_t n = TemporalDate::dayNumber(year, month, day);
    return TemporalDate{n, n, DatePrecision::DAY};
}

std::optional<TemporalDate> makeMonth(int year, int month) {
    if (!validYear(year) || month < 1 || month > 12) return std::nullopt;
    return TemporalDate{TemporalDate::dayNumber(year, month, 1),
                        TemporalDate::dayNumber(year, month, daysInMonth(year, month)), DatePrecision::MONTH};
}

std::optional<TemporalDate> makeYears(int firstYear, int lastYear) {
    if (!validYear(firstYear) || !validYear(lastYear) || lastYear < firstYear) return std::nullopt;
    return TemporalDate{TemporalDate::dayNumber(firstYear, 1, 1), TemporalDate::dayNumber(lastYear, 12, 31),
                        DatePrecision::YEAR};
}

}  // namespace

int32_t TemporalDate::dayNumber(int year, int month, int day) {
    // Days from civil (H. Hinnant), shifted so that 1900-01-01 is day 0.
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int yearOfEra = year - era * 400;
    const int dayOfYear = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    const int32_t DAYS_FROM_1900_TO_1970 = 25567;
    return era * 146097 + dayOfEra - 719468 + DAYS_FROM_1900_TO_1970;
}

bool TemporalDate::overlaps(const TemporalDate& other) const {
    return firstDay <= other.lastDay && other.firstDay <= lastDay;
}

namespace {

struct CivilDate {
    int year;
    int month;
    int day;
};

CivilDate civilFromDay(int32_t dayNumber) {
    // Civil from days (H. Hinnant), for day numbers counted from 1900-01-01.
    const int32_t DAYS_FROM_1900_TO_1970 = 25567;
    const int z = dayNumber - DAYS_FROM_1900_TO_1970 + 719468;
    const int era = (z >= 0 ? z : z - 146096) / 146097;
    const int dayOfEra = z - era * 146097;
    const int yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const int dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const int mp = (5 * dayOfYear + 2) / 153;
    const int day = dayOfYear - (153 * mp + 2) / 5 + 1;
    const int month = mp < 10 ? mp + 3 : mp - 9;
    return CivilDate{yearOfEra + era * 400 + (month <= 2 ? 1 : 0), month, day};
}

std::string twoDigits(int n) { return (n < 10 ? "0" : "") + std::to_string(n); }

}  // namespace

std::string TemporalDate::toIso(int32_t day) { return display(day, DatePrecision::DAY); }

std::string TemporalDate::display(int32_t day, DatePrecision precision) {
    const CivilDate c = civilFromDay(day);
    std::string out = std::to_string(c.year);
    if (precision == DatePrecision::YEAR) return out;
    out += "-" + twoDigits(c.month);
    if (precision == DatePrecision::MONTH) return out;
    return out + "-" + twoDigits(c.day);
}

std::string TemporalDate::displayLong(int32_t day, DatePrecision precision) {
    static const char* const MONTHS[] = {"January", "February", "March",     "April",   "May",      "June",
                                         "July",    "August",   "September", "October", "November", "December"};
    const CivilDate c = civilFromDay(day);
    std::string out = std::to_string(c.year);
    if (precision == DatePrecision::YEAR) return out;
    out = std::string(MONTHS[c.month - 1]) + " " + out;
    if (precision == DatePrecision::MONTH) return out;
    return std::to_string(c.day) + " " + out;
}

std::optional<int32_t> TemporalDate::fromIso(const std::string& iso) {
    static const std::regex STRICT_ISO("^(\\d{4})-(\\d{2})-(\\d{2})$");
    std::smatch m;
    if (!std::regex_match(iso, m, STRICT_ISO)) return std::nullopt;
    auto date = makeDay(std::stoi(m[1].str()), std::stoi(m[2].str()), std::stoi(m[3].str()));
    if (!date) return std::nullopt;
    return date->firstDay;
}

std::string TemporalDate::precisionName(DatePrecision precision) {
    switch (precision) {
        case DatePrecision::DAY:
            return "day";
        case DatePrecision::MONTH:
            return "month";
        default:
            return "year";
    }
}

std::optional<DatePrecision> TemporalDate::precisionFromName(const std::string& name) {
    if (name == "day") return DatePrecision::DAY;
    if (name == "month") return DatePrecision::MONTH;
    if (name == "year") return DatePrecision::YEAR;
    return std::nullopt;
}

std::optional<TemporalDate> TemporalDate::parse(const std::string& text) {
    using std::regex;
    const auto flags = regex::ECMAScript | regex::icase;
    const std::string month = MONTH_PATTERN;
    static const regex ISO_DAY("\\b(\\d{4})-(\\d{1,2})-(\\d{1,2})\\b", flags);
    static const regex DAY_MONTH_YEAR("\\b(\\d{1,2})(?:st|nd|rd|th)?\\s+" + month + ",?\\s+(\\d{4})\\b", flags);
    static const regex MONTH_DAY_YEAR("\\b" + month + "\\s+(\\d{1,2})(?:st|nd|rd|th)?,?\\s+(\\d{4})\\b", flags);
    static const regex MONTH_YEAR("\\b" + month + ",?\\s+(\\d{4})\\b", flags);
    static const regex YEAR_DASH("\\b(\\d{4})\\s*(?:-|\u2013|to)\\s*(\\d{4}|\\d{2})\\b", flags);
    static const regex YEAR("\\b(\\d{4})\\b", flags);

    std::smatch m;
    auto num = [&m](int i) { return std::stoi(m[i].str()); };
    if (std::regex_search(text, m, ISO_DAY)) return makeDay(num(1), num(2), num(3));
    if (std::regex_search(text, m, DAY_MONTH_YEAR)) return makeDay(num(3), monthFromName(m[2].str()), num(1));
    if (std::regex_search(text, m, MONTH_DAY_YEAR)) return makeDay(num(3), monthFromName(m[1].str()), num(2));
    if (std::regex_search(text, m, MONTH_YEAR)) return makeMonth(num(2), monthFromName(m[1].str()));
    if (std::regex_search(text, m, YEAR_DASH)) {
        int first = num(1);
        int second = num(2);
        if (m[2].length() == 4) return makeYears(first, second);
        if (second == (first + 1) % 100) return makeYears(first, first + 1);  // season, e.g. "2014-15"
        auto isoMonth = makeMonth(first, second);  // e.g. "2006-03"
        if (isoMonth) return isoMonth;
    }
    // A bare year: skip numbers that are not plausible years, e.g. "1053 kHz in 2004".
    for (std::sregex_iterator it(text.begin(), text.end(), YEAR), end; it != end; ++it) {
        auto year = makeYears(std::stoi((*it)[1].str()), std::stoi((*it)[1].str()));
        if (year) return year;
    }
    return std::nullopt;
}
