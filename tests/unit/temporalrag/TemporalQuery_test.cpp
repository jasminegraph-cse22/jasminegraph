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

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "../../../src/temporalrag/query/TemporalQuestion.h"
#include "../../../src/temporalrag/query/TemporalRanker.h"
#include "../../../src/temporalrag/retrieval/RelationSimCache.h"
#include "gtest/gtest.h"

using json = nlohmann::json;

namespace {

const int32_t TODAY = TemporalDate::dayNumber(2026, 12, 26);

int32_t day(int y, int m, int d) { return TemporalDate::dayNumber(y, m, d); }

FactRecord record(const std::string& o, std::optional<int32_t> from, std::optional<int32_t> to, double nodeSim,
                  const std::string& type = "point") {
    FactRecord f;
    f.subject = "Radio City";
    f.predicate = "launched in";
    f.object = o;
    f.validFrom = from;
    f.validTo = to;
    f.fromPrecision = f.toPrecision = DatePrecision::YEAR;
    f.timeType = (from || to) ? type : "";
    f.nodeSim = nodeSim;
    f.edgeId = o;
    return f;
}

}  // namespace

TEST(TemporalQuestionTest, PlainQuestionsHaveNoFilter) {
    const auto q = TemporalQuestion::parse("Who is the CEO of Radio City?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::NONE);
    EXPECT_FALSE(q.isTemporal());

    const auto when = TemporalQuestion::parse("When did Radio City launch in Chennai?", TODAY);
    EXPECT_EQ(when.filter, TimeFilter::NONE);
    EXPECT_TRUE(when.asksWhen);
    EXPECT_TRUE(when.isTemporal());

    const auto first = TemporalQuestion::parse("Which was the first city Radio City launched in?", TODAY);
    EXPECT_TRUE(first.wantsFirst);
    EXPECT_FALSE(first.wantsLast);
}

TEST(TemporalQuestionTest, DateKeywords) {
    auto q = TemporalQuestion::parse("Which cities did Radio City launch in 2006?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::AS_OF);
    EXPECT_EQ(q.rangeStart, day(2006, 1, 1));
    EXPECT_EQ(q.rangeEnd, day(2006, 12, 31));
    EXPECT_EQ(q.precision, DatePrecision::YEAR);

    q = TemporalQuestion::parse("Where did it broadcast before 2004?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::BEFORE);
    EXPECT_EQ(q.rangeStart, day(2004, 1, 1));

    q = TemporalQuestion::parse("Where did it broadcast until 2004?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::BEFORE);
    EXPECT_EQ(q.rangeStart, day(2005, 1, 1));

    q = TemporalQuestion::parse("Which stations opened after July 2006?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::AFTER);
    EXPECT_EQ(q.rangeEnd, day(2006, 7, 31));

    q = TemporalQuestion::parse("What has it done since 2010?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::AFTER);
    EXPECT_EQ(q.rangeEnd, day(2009, 12, 31));

    q = TemporalQuestion::parse("What happened between 2001 and 2004?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::BETWEEN);
    EXPECT_EQ(q.rangeStart, day(2001, 1, 1));
    EXPECT_EQ(q.rangeEnd, day(2004, 12, 31));
}

TEST(TemporalQuestionTest, KeywordsNeedADateRightAfter) {
    // "by" and "from" here are not time words: the date stands on its own.
    auto q = TemporalQuestion::parse("Which company was founded by Ashit Kukian in 2001?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::AS_OF);
    q = TemporalQuestion::parse("Was it broadcasting from Mumbai in 2004?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::AS_OF);
}

TEST(TemporalQuestionTest, CurrentMeansToday) {
    const auto q = TemporalQuestion::parse("Who is currently the CEO?", TODAY);
    EXPECT_EQ(q.filter, TimeFilter::AS_OF);
    EXPECT_TRUE(q.isCurrent);
    EXPECT_EQ(q.rangeStart, TODAY);
    EXPECT_EQ(q.describe(), "as of today (2026-12-26)");
}

TEST(TemporalRankerTest, TimeWeightPerFilter) {
    TemporalQuestion asOf2006 = TemporalQuestion::parse("in 2006", TODAY);
    EXPECT_EQ(TemporalRanker::timeWeight(record("Chennai", day(2006, 7, 7), day(2006, 7, 7), 1), asOf2006), 1.0);
    EXPECT_EQ(TemporalRanker::timeWeight(record("Mumbai", day(2004, 1, 1), day(2004, 12, 31), 1), asOf2006), 0.0);
    EXPECT_EQ(TemporalRanker::timeWeight(record("CEO", day(2005, 1, 1), std::nullopt, 1, "start"), asOf2006), 1.0);
    EXPECT_EQ(TemporalRanker::timeWeight(record("X", std::nullopt, day(2010, 1, 1), 1, "end"), asOf2006),
              TemporalRanker::UNDATED_WEIGHT);
    EXPECT_EQ(TemporalRanker::timeWeight(record("Undated", std::nullopt, std::nullopt, 1), asOf2006),
              TemporalRanker::UNDATED_WEIGHT);

    TemporalQuestion plain = TemporalQuestion::parse("Who owns it?", TODAY);
    EXPECT_EQ(TemporalRanker::timeWeight(record("Undated", std::nullopt, std::nullopt, 1), plain), 1.0);

    TemporalQuestion before = TemporalQuestion::parse("before 2004", TODAY);
    EXPECT_EQ(TemporalRanker::timeWeight(record("B", day(2001, 1, 1), day(2001, 12, 31), 1), before), 1.0);
    EXPECT_EQ(TemporalRanker::timeWeight(record("M", day(2004, 1, 1), day(2004, 12, 31), 1), before), 0.0);

    TemporalQuestion after = TemporalQuestion::parse("after 2004", TODAY);
    EXPECT_EQ(TemporalRanker::timeWeight(record("C", day(2006, 7, 7), day(2006, 7, 7), 1), after), 1.0);
    EXPECT_EQ(TemporalRanker::timeWeight(record("M", day(2004, 1, 1), day(2004, 12, 31), 1), after), 0.0);
    EXPECT_EQ(TemporalRanker::timeWeight(record("Open", day(2001, 1, 1), std::nullopt, 1, "start"), after), 1.0);
}

TEST(TemporalRankerTest, CombinedSimilarityAndHopPenalty) {
    FactRecord f = record("Chennai", std::nullopt, std::nullopt, 0.5);
    EXPECT_DOUBLE_EQ(TemporalRanker::combinedSimilarity(f), 0.5);
    f.relSim = 1.0;
    EXPECT_DOUBLE_EQ(TemporalRanker::combinedSimilarity(f), 0.6 * 0.5 + 0.4 * 1.0);
    f.relSim = -0.3;  // clamped to 0
    EXPECT_DOUBLE_EQ(TemporalRanker::combinedSimilarity(f), 0.3);

    FactRecord near = record("A", std::nullopt, std::nullopt, 0.5);
    FactRecord far = record("B", std::nullopt, std::nullopt, 0.5);
    far.hop = 2;
    const auto ranked = TemporalRanker::rank({far, near}, TemporalQuestion::parse("Who?", TODAY));
    ASSERT_EQ(ranked.size(), 2u);
    EXPECT_EQ(ranked[0].object, "A");
    EXPECT_DOUBLE_EQ(ranked[1].score, 0.5 * TemporalRanker::HOP2_FACTOR);
}

TEST(TemporalRankerTest, DedupeAndPairStartEnd) {
    FactRecord a = record("Chennai", day(2006, 7, 7), day(2006, 7, 7), 0.4);
    FactRecord b = a;
    b.nodeSim = 0.9;
    b.partition = 1;
    EXPECT_EQ(TemporalRanker::dedupe({a, b}).size(), 1u);
    EXPECT_DOUBLE_EQ(TemporalRanker::dedupe({a, b})[0].nodeSim, 0.9);

    FactRecord start = record("Radio City", day(2005, 1, 1), std::nullopt, 0.5, "start");
    start.subject = "Ashit Kukian";
    start.predicate = "CEO of";
    FactRecord end = record("Radio City", std::nullopt, day(2012, 12, 31), 0.6, "end");
    end.subject = "Ashit Kukian";
    end.predicate = "ceo of";  // same fact, different case
    const auto paired = TemporalRanker::pairStartEnd({start, end});
    ASSERT_EQ(paired.size(), 1u);
    EXPECT_EQ(paired[0].timeType, "interval");
    EXPECT_EQ(*paired[0].validFrom, day(2005, 1, 1));
    EXPECT_EQ(*paired[0].validTo, day(2012, 12, 31));
}

TEST(TemporalRankerTest, FirstOrdersRelevantFactsByDate) {
    std::vector<FactRecord> facts = {record("Chennai", day(2006, 7, 7), day(2006, 7, 7), 0.9),
                                     record("Bengaluru", day(2001, 1, 1), day(2001, 12, 31), 0.6),
                                     record("Mumbai", day(2004, 1, 1), day(2004, 12, 31), 0.8),
                                     record("Owner", std::nullopt, std::nullopt, 0.95)};
    const auto first = TemporalRanker::rank(facts, TemporalQuestion::parse("Which city was first?", TODAY));
    ASSERT_EQ(first.size(), 4u);
    EXPECT_EQ(first[0].object, "Bengaluru");
    EXPECT_EQ(first[3].object, "Owner");  // undated facts go last

    const auto latest = TemporalRanker::rank(facts, TemporalQuestion::parse("Which was the latest city?", TODAY));
    EXPECT_EQ(latest[0].object, "Chennai");

    const auto in2004 = TemporalRanker::rank(facts, TemporalQuestion::parse("Where did it launch in 2004?", TODAY));
    ASSERT_EQ(in2004.size(), 2u);  // Mumbai and the undated fact at half weight
    EXPECT_EQ(in2004[0].object, "Mumbai");
}

TEST(TemporalRankerTest, FactJsonRoundTrip) {
    const json j = {{"subject", "Radio City"}, {"predicate", "launched in"}, {"object", "Chennai"},
                    {"valid_from", "2006-07-07"}, {"valid_to", "2006-07-07"},  {"valid_from_prec", "day"},
                    {"valid_to_prec", "day"},     {"time_type", "point"},      {"edge_id", "17"},
                    {"partition", 1},             {"hop", 2},                  {"node_sim", 0.7},
                    {"rel_sim", nullptr}};
    const auto f = FactRecord::fromJson(j);
    ASSERT_TRUE(f.has_value());
    EXPECT_EQ(*f->validFrom, day(2006, 7, 7));
    EXPECT_EQ(f->hop, 2);
    EXPECT_FALSE(f->relSim.has_value());
    EXPECT_EQ(f->toJson()["valid_to"], "2006-07-07");

    EXPECT_FALSE(FactRecord::fromJson(json{{"subject", "x"}}).has_value());
    EXPECT_FALSE(FactRecord::fromJson(json::array()).has_value());
    const auto badDate = FactRecord::fromJson(json{{"subject", "a"}, {"predicate", "b"}, {"object", "c"},
                                                   {"valid_from", "2006-13-01"}});
    ASSERT_TRUE(badDate.has_value());
    EXPECT_FALSE(badDate->dated());
}

TEST(RelationSimCacheTest, CacheThenIndexThenEmbed) {
    int indexCalls = 0;
    int embedCalls = 0;
    RelationSimCache cache(
        {1.0f, 0.0f}, 2, [](const std::string& type) { return type == "launched in"; },
        [&](const std::string&) {
            indexCalls++;
            return std::vector<float>{1.0f, 0.0f};
        },
        [&](const std::string& type) {
            embedCalls++;
            if (type == "broken") return std::vector<float>{1.0f};  // wrong size
            return std::vector<float>{0.0f, 1.0f};
        });
    EXPECT_DOUBLE_EQ(cache.similarity("launched in").value_or(-1), 1.0);
    EXPECT_DOUBLE_EQ(cache.similarity("launched in").value_or(-1), 1.0);
    EXPECT_EQ(indexCalls, 1);
    EXPECT_DOUBLE_EQ(cache.similarity("ceo of").value_or(-1), 0.0);
    EXPECT_FALSE(cache.similarity("broken").has_value());
    EXPECT_FALSE(cache.similarity("broken").has_value());
    EXPECT_EQ(embedCalls, 2);
    EXPECT_EQ(cache.embedCalls(), 2u);
}

TEST(RelationSimCacheTest, CosineEdgeCases) {
    EXPECT_FALSE(RelationSimCache::cosine({}, {}).has_value());
    EXPECT_FALSE(RelationSimCache::cosine({1, 0}, {0, 0}).has_value());
    EXPECT_FALSE(RelationSimCache::cosine({1, 0}, {1, 0, 0}).has_value());
    EXPECT_NEAR(RelationSimCache::cosine({1, 1}, {1, 0}).value(), 0.70710678, 1e-6);
}
