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

#include "../../../src/temporalrag/time/TemporalDate.h"

#include "gtest/gtest.h"

static void expectRange(const std::string& text, int32_t first, int32_t last, DatePrecision precision) {
    auto date = TemporalDate::parse(text);
    ASSERT_TRUE(date.has_value()) << text;
    EXPECT_EQ(date->firstDay, first) << text;
    EXPECT_EQ(date->lastDay, last) << text;
    EXPECT_EQ(date->precision, precision) << text;
}

static int32_t day(int y, int m, int d) { return TemporalDate::dayNumber(y, m, d); }

TEST(TemporalDateTest, DayNumberStartsAt1900) {
    EXPECT_EQ(day(1900, 1, 1), 0);
    EXPECT_EQ(day(1900, 3, 1), 59);  // 1900 is not a leap year
    EXPECT_EQ(day(2010, 1, 1), 40177);
    EXPECT_EQ(day(2019, 1, 15), 43478);
    EXPECT_EQ(day(2024, 3, 1), 45350);
}

TEST(TemporalDateTest, ParsesSingleDays) {
    expectRange("2006-07-07", day(2006, 7, 7), day(2006, 7, 7), DatePrecision::DAY);
    expectRange("7 July 2006", day(2006, 7, 7), day(2006, 7, 7), DatePrecision::DAY);
    expectRange("on 3rd Jul. 2001", day(2001, 7, 3), day(2001, 7, 3), DatePrecision::DAY);
    expectRange("July 7, 2006", day(2006, 7, 7), day(2006, 7, 7), DatePrecision::DAY);
    expectRange("29 February 2024", day(2024, 2, 29), day(2024, 2, 29), DatePrecision::DAY);
}

TEST(TemporalDateTest, ParsesMonths) {
    expectRange("October 2026", day(2026, 10, 1), day(2026, 10, 31), DatePrecision::MONTH);
    expectRange("sept 2005", day(2005, 9, 1), day(2005, 9, 30), DatePrecision::MONTH);
    expectRange("2024-02", day(2024, 2, 1), day(2024, 2, 29), DatePrecision::MONTH);
}

TEST(TemporalDateTest, ParsesYearsAndSpans) {
    expectRange("2004", day(2004, 1, 1), day(2004, 12, 31), DatePrecision::YEAR);
    expectRange("2026 World Cup", day(2026, 1, 1), day(2026, 12, 31), DatePrecision::YEAR);
    expectRange("2014-15", day(2014, 1, 1), day(2015, 12, 31), DatePrecision::YEAR);
    expectRange("2008-09", day(2008, 1, 1), day(2009, 12, 31), DatePrecision::YEAR);
    expectRange("2001 to 2004", day(2001, 1, 1), day(2004, 12, 31), DatePrecision::YEAR);
    expectRange("decade 2000", day(2000, 1, 1), day(2000, 12, 31), DatePrecision::YEAR);
    expectRange("1053 kHz since 2004", day(2004, 1, 1), day(2004, 12, 31), DatePrecision::YEAR);
}

TEST(TemporalDateTest, RejectsTextWithoutValidDate) {
    for (const std::string text : {"", "current", "ongoing", "age 11", "91.0", "1850", "30 February 2006"}) {
        EXPECT_FALSE(TemporalDate::parse(text).has_value()) << text;
    }
}

TEST(TemporalDateTest, DisplaysAtPrecision) {
    const int32_t d = TemporalDate::dayNumber(2006, 7, 7);
    EXPECT_EQ(TemporalDate::display(d, DatePrecision::DAY), "2006-07-07");
    EXPECT_EQ(TemporalDate::display(d, DatePrecision::MONTH), "2006-07");
    EXPECT_EQ(TemporalDate::displayLong(d, DatePrecision::DAY), "7 July 2006");
    EXPECT_EQ(TemporalDate::displayLong(d, DatePrecision::MONTH), "July 2006");
    EXPECT_EQ(TemporalDate::displayLong(d, DatePrecision::YEAR), "2006");
    EXPECT_EQ(TemporalDate::displayLong(TemporalDate::dayNumber(1999, 12, 31), DatePrecision::DAY), "31 December 1999");
}

TEST(TemporalDateTest, OverlapsComparesRanges) {
    auto year2006 = TemporalDate::parse("2006").value();
    EXPECT_TRUE(year2006.overlaps(TemporalDate::parse("7 July 2006").value()));
    EXPECT_TRUE(year2006.overlaps(TemporalDate::parse("2005-06").value()));
    EXPECT_FALSE(year2006.overlaps(TemporalDate::parse("3 July 2001").value()));
}
