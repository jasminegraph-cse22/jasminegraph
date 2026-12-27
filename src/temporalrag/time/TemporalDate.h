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

#pragma once

#include <cstdint>
#include <optional>
#include <string>

enum class DatePrecision { DAY, MONTH, YEAR };

/**
 * A date found in free text, such as an edge's `when` property or a user question.
 * It is stored as the range of days it covers, counted from 1900-01-01 (day 0):
 * "2006" covers the whole year, "July 2006" the whole month, "7 July 2006" one day.
 */
struct TemporalDate {
    int32_t firstDay;
    int32_t lastDay;
    DatePrecision precision;

    static constexpr int MIN_YEAR = 1900;
    static constexpr int MAX_YEAR = 2199;

    /**
     * Finds the first date expression in text. Recognised forms, most specific first:
     * "2006-07-07", "7 July 2006", "July 7, 2006", "July 2006", year spans "2014-15" and
     * "2001-2004", "2006-03", and a bare year "2006" (also inside "2026 World Cup").
     * "YYYY-YY" where YY is the next year is read as a span (a season), not a month.
     * Returns nullopt for text without a date ("current", "age 11") or with years
     * outside [MIN_YEAR, MAX_YEAR].
     */
    static std::optional<TemporalDate> parse(const std::string& text);

    /** Day number of a calendar date, counted from 1900-01-01. */
    static int32_t dayNumber(int year, int month, int day);

    /** True if the two date ranges share at least one day. */
    bool overlaps(const TemporalDate& other) const;

    /** "YYYY-MM-DD" for a day number. */
    static std::string toIso(int32_t day);

    /** Day number of a strict "YYYY-MM-DD" string; nullopt for anything else or an invalid date. */
    static std::optional<int32_t> fromIso(const std::string& iso);

    /** "day", "month" or "year". */
    static std::string precisionName(DatePrecision precision);

    /** Inverse of precisionName; nullopt for unknown text. */
    static std::optional<DatePrecision> precisionFromName(const std::string& name);

    /** A day shown at a precision: "2006-07-07", "2006-07" or "2006". */
    static std::string display(int32_t day, DatePrecision precision);

    /** The same in words, for LLM prompts: "7 July 2006", "July 2006" or "2006". */
    static std::string displayLong(int32_t day, DatePrecision precision);
};
