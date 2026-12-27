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

#include "TemporalQuestion.h"

#include <regex>

#include "../common/TextUtil.h"

namespace {

bool has(const std::string& text, const std::regex& pattern) { return std::regex_search(text, pattern); }

}  // namespace

TemporalQuestion TemporalQuestion::parse(const std::string& question, int32_t today) {
    TemporalQuestion q;
    const std::string lower = TemporalText::toLower(question);

    static const std::regex FIRST("\\b(first|earliest|initially|originally|oldest)\\b");
    static const std::regex LAST("\\b(latest|most recent|most recently|last|newest|recently)\\b");
    static const std::regex WHEN("\\b(when|what year|which year|what date|which date|what month|how long ago)\\b");
    static const std::regex CURRENT("\\b(now|currently|current|today|at present|presently|these days)\\b");
    // A keyword counts only when a date follows it directly, so "founded by X in 2001" is not BEFORE and
    // "broadcasting from Mumbai in 2004" is not AFTER.
    static const std::string DATE_NEXT =
        "\\s+(?:the\\s+)?(?:year\\s+)?(?=\\d|jan|feb|mar|apr|may|jun|jul|aug|sep|oct|nov|dec)";
    static const std::regex BEFORE_EXCLUSIVE("\\b(before|prior to|earlier than)" + DATE_NEXT);
    static const std::regex BEFORE_INCLUSIVE("\\b(until|till|up to|by)" + DATE_NEXT);
    static const std::regex AFTER_EXCLUSIVE("\\b(after|later than|following)" + DATE_NEXT);
    static const std::regex AFTER_INCLUSIVE("\\b(since|from|starting in|starting from)" + DATE_NEXT);
    static const std::regex BETWEEN("\\bbetween\\s+(.+?)\\s+and\\s+(.+)");
    static const std::regex FROM_TO("\\bfrom\\s+(.+?)\\s+(?:to|until|till)\\s+(.+)");

    q.wantsFirst = has(lower, FIRST);
    q.wantsLast = !q.wantsFirst && has(lower, LAST);
    q.asksWhen = has(lower, WHEN);

    std::smatch m;
    if (std::regex_search(lower, m, BETWEEN) || std::regex_search(lower, m, FROM_TO)) {
        const auto start = TemporalDate::parse(m[1].str());
        const auto end = TemporalDate::parse(m[2].str());
        if (start && end && start->firstDay <= end->lastDay) {
            q.filter = TimeFilter::BETWEEN;
            q.rangeStart = start->firstDay;
            q.rangeEnd = end->lastDay;
            q.precision = start->precision;
            return q;
        }
    }

    const auto date = TemporalDate::parse(question);
    if (date) {
        q.precision = date->precision;
        if (has(lower, BEFORE_EXCLUSIVE)) {
            q.filter = TimeFilter::BEFORE;
            q.rangeStart = date->firstDay;
            q.rangeEnd = date->firstDay;
        } else if (has(lower, BEFORE_INCLUSIVE)) {
            q.filter = TimeFilter::BEFORE;
            q.rangeStart = date->lastDay + 1;
            q.rangeEnd = date->lastDay + 1;
        } else if (has(lower, AFTER_EXCLUSIVE)) {
            q.filter = TimeFilter::AFTER;
            q.rangeStart = date->lastDay;
            q.rangeEnd = date->lastDay;
        } else if (has(lower, AFTER_INCLUSIVE)) {
            q.filter = TimeFilter::AFTER;
            q.rangeStart = date->firstDay - 1;
            q.rangeEnd = date->firstDay - 1;
        } else {
            q.filter = TimeFilter::AS_OF;
            q.rangeStart = date->firstDay;
            q.rangeEnd = date->lastDay;
        }
        return q;
    }

    if (has(lower, CURRENT)) {
        q.filter = TimeFilter::AS_OF;
        q.isCurrent = true;
        q.rangeStart = today;
        q.rangeEnd = today;
        q.precision = DatePrecision::DAY;
    }
    return q;
}

std::string TemporalQuestion::describe() const {
    std::string out;
    const std::string prec = TemporalDate::precisionName(precision);
    switch (filter) {
        case TimeFilter::AS_OF:
            out = isCurrent ? "as of today (" + TemporalDate::toIso(rangeStart) + ")"
                            : "as of " + TemporalDate::display(rangeStart, precision) + " (" + prec + ")";
            break;
        case TimeFilter::BEFORE:
            out = "before " + TemporalDate::toIso(rangeStart);
            break;
        case TimeFilter::AFTER:
            out = "after " + TemporalDate::toIso(rangeEnd);
            break;
        case TimeFilter::BETWEEN:
            out = "between " + TemporalDate::toIso(rangeStart) + " and " + TemporalDate::toIso(rangeEnd);
            break;
        default:
            out = "no time limit";
    }
    if (wantsFirst) out += ", earliest first";
    if (wantsLast) out += ", latest first";
    if (asksWhen) out += ", asks for a date";
    return out;
}
