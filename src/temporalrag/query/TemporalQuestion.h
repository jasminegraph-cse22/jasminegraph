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

#include "../time/TemporalDate.h"

/** How the question limits time. CURRENT is AS_OF today. */
enum class TimeFilter { NONE, AS_OF, BEFORE, AFTER, BETWEEN };

/**
 * The time constraint of a question, found by rules (no LLM), so it is fast, repeatable and testable.
 *
 * rangeStart/rangeEnd are day numbers:
 *  - AS_OF, BETWEEN: the range [rangeStart, rangeEnd] the facts must overlap.
 *  - BEFORE: facts must start before rangeStart ("before 2004" -> 2004-01-01; "until 2004" -> 2005-01-01).
 *  - AFTER: facts must reach past rangeEnd ("after 2005" -> 2005-12-31; "since 2005" -> 2004-12-31).
 */
struct TemporalQuestion {
    TimeFilter filter = TimeFilter::NONE;
    int32_t rangeStart = 0;
    int32_t rangeEnd = 0;
    DatePrecision precision = DatePrecision::DAY;
    bool wantsFirst = false;  // "first", "earliest": order by date ascending
    bool wantsLast = false;   // "latest", "most recent": order by date descending
    bool asksWhen = false;    // "when", "what year": the answer is a date
    bool isCurrent = false;   // "now", "currently": AS_OF today

    /** today is the day number used for "now"/"currently". */
    static TemporalQuestion parse(const std::string& question, int32_t today);

    /** One line for logs and the telnet output, e.g. "as of 2006 (year)". */
    std::string describe() const;

    /** True when the question restricts or orders by time in any way. */
    bool isTemporal() const { return filter != TimeFilter::NONE || wantsFirst || wantsLast || asksWhen; }
};
