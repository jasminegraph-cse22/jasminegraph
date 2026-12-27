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
#include <unordered_set>

#include "../../../src/temporalrag/extraction/TemporalFact.h"
#include "../../../src/temporalrag/extraction/TemporalTupleStreamer.h"
#include "gtest/gtest.h"

using json = nlohmann::json;

namespace {

json fact(const std::string& s, const std::string& p, const std::string& o, const std::string& timeType = "",
          const std::string& from = "", const std::string& to = "") {
    return {{"s", s}, {"s_type", "Organization"}, {"p", p}, {"o", o},       {"o_type", "City"},
            {"time_type", timeType}, {"from", from}, {"to", to}};
}

}  // namespace

TEST(TemporalFactTest, PointWithDayPrecision) {
    auto edge = TemporalFact::toEdgeJson(fact("Radio City", "launched in", "Chennai", "point", "7 July 2006"));
    ASSERT_TRUE(edge.has_value());
    const json& p = (*edge)["properties"];
    EXPECT_EQ(p["type"], "launched in");
    EXPECT_EQ(p["valid_from"], "2006-07-07");
    EXPECT_EQ(p["valid_to"], "2006-07-07");
    EXPECT_EQ(p["valid_from_prec"], "day");
    EXPECT_EQ(p["time_type"], "point");
    EXPECT_EQ(p["time_text"], "7 July 2006");
    EXPECT_EQ(p["id"], "radio_city_launched_in_chennai_2006-07-07_2006-07-07");
    EXPECT_EQ((*edge)["source"]["id"], "radio_city");
    EXPECT_EQ((*edge)["source"]["properties"]["name"], "Radio City");
    EXPECT_EQ((*edge)["source"]["properties"]["label"], "Organization");
    EXPECT_EQ((*edge)["destination"]["properties"]["label"], "City");
    // The native store reads every property with get<std::string>().
    for (const auto& item : p.items()) EXPECT_TRUE(item.value().is_string()) << item.key();
}

TEST(TemporalFactTest, YearPointCoversTheWholeYear) {
    auto edge = TemporalFact::toEdgeJson(fact("Radio City", "launched in", "Mumbai", "point", "2004"));
    ASSERT_TRUE(edge.has_value());
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2004-01-01");
    EXPECT_EQ((*edge)["properties"]["valid_to"], "2004-12-31");
    EXPECT_EQ((*edge)["properties"]["valid_from_prec"], "year");
}

TEST(TemporalFactTest, StartEndAndInterval) {
    auto start = TemporalFact::toEdgeJson(fact("Ashit Kukian", "CEO of", "Radio City", "start", "2005"));
    ASSERT_TRUE(start.has_value());
    EXPECT_EQ((*start)["properties"]["valid_from"], "2005-01-01");
    EXPECT_FALSE((*start)["properties"].contains("valid_to"));

    auto end = TemporalFact::toEdgeJson(fact("A", "worked at", "B", "end", "", "March 2010"));
    ASSERT_TRUE(end.has_value());
    EXPECT_EQ((*end)["properties"]["valid_to"], "2010-03-31");
    EXPECT_FALSE((*end)["properties"].contains("valid_from"));

    auto span = TemporalFact::toEdgeJson(fact("A", "lived in", "B", "", "2001", "2003"));
    ASSERT_TRUE(span.has_value());
    EXPECT_EQ((*span)["properties"]["time_type"], "interval");
    EXPECT_EQ((*span)["properties"]["valid_from"], "2001-01-01");
    EXPECT_EQ((*span)["properties"]["valid_to"], "2003-12-31");
    EXPECT_EQ((*span)["properties"]["time_text"], "2001 to 2003");
}

TEST(TemporalFactTest, UndatedAndContradictoryFactsKeepNoRange) {
    auto undated = TemporalFact::toEdgeJson(fact("Radio City", "owned by", "Music Broadcast Limited"));
    ASSERT_TRUE(undated.has_value());
    EXPECT_FALSE((*undated)["properties"].contains("valid_from"));
    EXPECT_FALSE((*undated)["properties"].contains("time_type"));

    auto reversed = TemporalFact::toEdgeJson(fact("A", "lived in", "B", "interval", "2010", "2001"));
    ASSERT_TRUE(reversed.has_value());
    EXPECT_FALSE((*reversed)["properties"].contains("valid_from"));
    EXPECT_FALSE((*reversed)["properties"].contains("time_text"));  // time words only on dated facts
}

TEST(TemporalFactTest, DatesNotInTheSourceAreDropped) {
    const std::string source = "Radio City was started in Mumbai in 2004. Abraham Thomas is the CEO. Season 2005-06.";
    json ceo = fact("Abraham Thomas", "CEO of", "Radio City", "start", "2008");
    ceo["time_text"] = "since 2008";
    auto edge = TemporalFact::toEdgeJson(ceo, nullptr, &source);
    ASSERT_TRUE(edge.has_value());  // the fact stays, the made-up date goes
    EXPECT_FALSE((*edge)["properties"].contains("valid_from"));
    EXPECT_FALSE((*edge)["properties"].contains("time_text"));

    json mumbai = fact("Radio City", "started in", "Mumbai", "point", "2004");
    mumbai["time_text"] = "Mumbai";  // not time words: replaced by the date text
    edge = TemporalFact::toEdgeJson(mumbai, nullptr, &source);
    ASSERT_TRUE(edge.has_value());
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2004-01-01");
    EXPECT_EQ((*edge)["properties"]["time_text"], "2004");

    auto end = TemporalFact::toEdgeJson(fact("A", "ran", "B", "interval", "2003", "2004"), nullptr, &source);
    ASSERT_TRUE(end.has_value());
    EXPECT_FALSE((*end)["properties"].contains("valid_from"));
    EXPECT_EQ((*end)["properties"]["valid_to"], "2004-12-31");
    EXPECT_EQ((*end)["properties"]["time_text"], "2004");

    // The year occurs ("May 2008"), but "since 2008" is not the source's words: the model moved a date.
    const std::string withMay = "Radio City forayed into New Media in May 2008. Abraham Thomas is the CEO.";
    edge = TemporalFact::toEdgeJson(ceo, nullptr, &withMay);
    ASSERT_TRUE(edge.has_value());
    EXPECT_FALSE((*edge)["properties"].contains("valid_from"));
    json media = fact("Radio City", "forayed into", "New Media", "point", "May 2008");
    media["time_text"] = "in  MAY 2008";  // case and spacing do not matter
    edge = TemporalFact::toEdgeJson(media, nullptr, &withMay);
    ASSERT_TRUE(edge.has_value());
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2008-05-01");

    EXPECT_TRUE(TemporalFact::yearInText(*TemporalDate::parse("2006"), source));  // "2005-06"
    EXPECT_FALSE(TemporalFact::yearInText(*TemporalDate::parse("2007"), source));
}

TEST(TemporalFactTest, DropsBadFacts) {
    std::string reason;
    EXPECT_FALSE(TemporalFact::toEdgeJson(fact("", "p", "o"), &reason).has_value());
    EXPECT_FALSE(TemporalFact::toEdgeJson(fact("It", "launched in", "Chennai"), &reason).has_value());
    EXPECT_EQ(reason, "pronoun as entity");
    EXPECT_FALSE(TemporalFact::toEdgeJson(fact("Radio City", "launched in", "7 July 2006"), &reason).has_value());
    EXPECT_EQ(reason, "date used as an entity");
    EXPECT_FALSE(TemporalFact::toEdgeJson(fact("Radio City", "is", "radio city"), &reason).has_value());
    EXPECT_FALSE(TemporalFact::toEdgeJson(json::array(), &reason).has_value());
    EXPECT_FALSE(TemporalFact::toEdgeJson(json{{"s", 1.5}, {"p", "x"}, {"o", "y"}}, &reason).has_value());
}

TEST(TemporalFactTest, NumbersAndLongValuesAreSafe) {
    json f = fact("Radio City", "frequency", "91.1 FM", "start", "");
    f["from"] = 2001;  // a number instead of a string
    auto edge = TemporalFact::toEdgeJson(f);
    ASSERT_TRUE(edge.has_value());
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2001-01-01");

    auto longEdge = TemporalFact::toEdgeJson(fact(std::string(1000, 'a'), std::string(500, 'p'), "B\nC"));
    ASSERT_TRUE(longEdge.has_value());
    EXPECT_LE((*longEdge)["source"]["properties"]["name"].get<std::string>().size(), TemporalFact::MAX_VALUE_BYTES);
    EXPECT_LE((*longEdge)["properties"]["type"].get<std::string>().size(), TemporalFact::MAX_PREDICATE_BYTES);
    EXPECT_LE((*longEdge)["properties"]["id"].get<std::string>().size(), TemporalFact::MAX_VALUE_BYTES);
    EXPECT_EQ((*longEdge)["destination"]["properties"]["name"], "B C");
}

TEST(TemporalFactTest, PureDateDetection) {
    EXPECT_TRUE(TemporalFact::isPureDate("2006"));
    EXPECT_TRUE(TemporalFact::isPureDate("7 July 2006"));
    EXPECT_TRUE(TemporalFact::isPureDate("July 7th, 2006"));
    EXPECT_TRUE(TemporalFact::isPureDate("2014-15"));
    EXPECT_FALSE(TemporalFact::isPureDate("Radio City"));
    EXPECT_FALSE(TemporalFact::isPureDate("Class of 2006"));
    EXPECT_FALSE(TemporalFact::isPureDate("91.1 FM"));
}

TEST(TemporalFactTest, CommonNounsAreDroppedUnlessTheTextNamesThePlace) {
    EXPECT_TRUE(TemporalFact::isGenericNoun("station"));
    EXPECT_TRUE(TemporalFact::isGenericNoun("its Office"));
    EXPECT_FALSE(TemporalFact::isGenericNoun("Radio City"));
    EXPECT_FALSE(TemporalFact::isGenericNoun("station manager"));

    std::string reason;
    EXPECT_FALSE(TemporalFact::toEdgeJson(fact("Radio City", "launched", "station"), &reason).has_value());
    EXPECT_EQ(reason, "common noun as entity");

    // The model's usual mistake on this sentence; the text names the place right after the noun.
    const std::string source = "In February 2009, Radio City launched its station in Pune.";
    auto edge = TemporalFact::toEdgeJson(fact("Radio City", "launched", "station", "point", "February 2009"), &reason,
                                         &source);
    ASSERT_TRUE(edge.has_value()) << reason;
    EXPECT_EQ((*edge)["properties"]["type"], "launchedStationIn");
    EXPECT_EQ((*edge)["destination"]["properties"]["name"], "Pune");
    EXPECT_EQ((*edge)["destination"]["properties"]["label"], "Place");
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2009-02-01");

    // A predicate that already holds the noun is kept; a multi-word name is taken whole.
    const std::string delhi = "The office at New Delhi opened in 2010.";
    edge = TemporalFact::toEdgeJson(fact("A", "openedOfficeAt", "the office"), &reason, &delhi);
    ASSERT_TRUE(edge.has_value()) << reason;
    EXPECT_EQ((*edge)["properties"]["type"], "openedOfficeAt");
    EXPECT_EQ((*edge)["destination"]["properties"]["name"], "New Delhi");

    EXPECT_FALSE(TemporalFact::namedPlaceFor("station", "its station in February 2009").has_value());
    EXPECT_FALSE(TemporalFact::namedPlaceFor("station", "its station in the north").has_value());
    EXPECT_FALSE(TemporalFact::namedPlaceFor("station", "its office in Pune").has_value());
}

TEST(TemporalFactTest, RepairsTheSmallModelsTimeMistakes) {
    const std::string source =
        "Priya Nair was the CFO of Corvane Foods from April 2012 to December 2019. Corvane Foods launched Morning "
        "Oats on 2 September 2011. Daniel Mercer was the CTO of Corvane Foods from 2009 until 2018. Vikram Sethi "
        "became CEO of Corvane Foods in January 2016.";
    auto withText = [](json f, const std::string& timeText) {
        f["time_text"] = timeText;
        return f;
    };
    std::string reason;

    // "start" with both dates is a period.
    auto edge = TemporalFact::toEdgeJson(
        withText(fact("Priya Nair", "cfoOf", "Corvane Foods", "start", "April 2012", "December 2019"),
                 "April 2012 to December 2019"), &reason, &source);
    ASSERT_TRUE(edge.has_value()) << reason;
    EXPECT_EQ((*edge)["properties"]["time_type"], "interval");
    EXPECT_EQ((*edge)["properties"]["valid_to"], "2019-12-31");

    // The date only in time_text.
    edge = TemporalFact::toEdgeJson(withText(fact("Corvane Foods", "launched", "Morning Oats", "point"),
                                             "2 September 2011"), &reason, &source);
    ASSERT_TRUE(edge.has_value()) << reason;
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2011-09-02");

    // A paraphrased time_text keeps dates that are each in the source.
    edge = TemporalFact::toEdgeJson(withText(fact("Daniel Mercer", "ctoOf", "Corvane Foods", "interval", "2009",
                                                  "2018"), "from 2009 to 2018"), &reason, &source);
    ASSERT_TRUE(edge.has_value()) << reason;
    EXPECT_EQ((*edge)["properties"]["valid_from"], "2009-01-01");
    EXPECT_EQ((*edge)["properties"]["valid_to"], "2018-12-31");

    // A role with one date is a start, whatever the model called it.
    edge = TemporalFact::toEdgeJson(withText(fact("Vikram Sethi", "ceoOf", "Corvane Foods", "point", "January 2016"),
                                             "January 2016"), &reason, &source);
    ASSERT_TRUE(edge.has_value()) << reason;
    EXPECT_EQ((*edge)["properties"]["time_type"], "start");
    EXPECT_FALSE((*edge)["properties"].contains("valid_to"));

    EXPECT_TRUE(TemporalFact::isRoleRelation("chairmanOf"));
    EXPECT_TRUE(TemporalFact::isRoleRelation("CEO of"));
    EXPECT_FALSE(TemporalFact::isRoleRelation("partOf"));
    EXPECT_FALSE(TemporalFact::isRoleRelation("launched"));
}

TEST(TemporalFactTest, EdgeKeyMatchesTheStoredEdgeId) {
    auto edge = TemporalFact::toEdgeJson(fact("Radio City", "launched in", "Chennai", "point", "7 July 2006"));
    ASSERT_TRUE(edge.has_value());
    EXPECT_EQ(TemporalFact::edgeKey("Radio City", "launched in", "Chennai", "2006-07-07", "2006-07-07"),
              (*edge)["properties"]["id"]);
    EXPECT_EQ(TemporalFact::edgeKey("A", "p", "B", "", ""), "a_p_b");
}

TEST(TemporalStreamerTest, StreamLinesFromBothEngines) {
    bool done = false;
    EXPECT_EQ(TemporalTupleStreamer::textFromStreamLine("{\"response\":\"{\\\"s\\\"\",\"done\":false}", "ollama",
                                                        &done).value_or("?"),
              "{\"s\"");
    EXPECT_FALSE(done);
    TemporalTupleStreamer::textFromStreamLine("{\"response\":\"\",\"done\":true}", "ollama", &done);
    EXPECT_TRUE(done);

    done = false;
    EXPECT_EQ(TemporalTupleStreamer::textFromStreamLine("data: {\"choices\":[{\"delta\":{\"content\":\"x\"}}]}",
                                                        "vllm", &done).value_or("?"),
              "x");
    EXPECT_FALSE(TemporalTupleStreamer::textFromStreamLine("data: [DONE]", "vllm", &done).has_value());
    EXPECT_TRUE(done);
    EXPECT_FALSE(TemporalTupleStreamer::textFromStreamLine("not json", "ollama", &done).has_value());
    EXPECT_FALSE(TemporalTupleStreamer::textFromStreamLine("data: [1]", "vllm", &done).has_value());
}

TEST(TemporalStreamerTest, RequestBodies) {
    const json ollama = json::parse(TemporalTupleStreamer::buildRequestBody("gemma3:4b", "ollama", "Some text."));
    EXPECT_EQ(ollama["model"], "gemma3:4b");
    EXPECT_TRUE(ollama["stream"].get<bool>());
    EXPECT_NE(ollama["prompt"].get<std::string>().find("Some text."), std::string::npos);
    EXPECT_EQ(ollama["options"]["temperature"], 0);

    const json vllm = json::parse(TemporalTupleStreamer::buildRequestBody("m", "vllm", "Other text."));
    EXPECT_NE(vllm["messages"][0]["content"].get<std::string>().find("Other text."), std::string::npos);
    // Broken UTF-8 in a chunk must not throw.
    EXPECT_NO_THROW(TemporalTupleStreamer::buildRequestBody("m", "ollama", "bad \xC3 byte"));
}

TEST(TemporalStreamerTest, ConsumeWritesEachFactOnce) {
    const std::string MUMBAI_2004 =
        "{\"s\":\"Radio City\",\"p\":\"launched in\",\"o\":\"Mumbai\",\"time_type\":\"point\",\"from\":\"2004\"}";
    SharedBuffer buffer(100);
    std::unordered_set<std::string> emitted;
    TemporalTupleStreamer::ChunkState state;
    state.buffer = &buffer;
    state.emittedIds = &emitted;
    TemporalTupleStreamer::consumeModelText(
        state, MUMBAI_2004);
    TemporalTupleStreamer::consumeModelText(state, "{\"s\":\"It\",\"p\":\"is\",\"o\":\"x\"} {bad json}");

    // A retry of the same chunk sees the same fact again: it is counted but not written twice.
    TemporalTupleStreamer::ChunkState retry;
    retry.buffer = &buffer;
    retry.emittedIds = &emitted;
    TemporalTupleStreamer::consumeModelText(
        retry, MUMBAI_2004);

    EXPECT_EQ(state.validFacts, 1);
    EXPECT_EQ(state.droppedFacts, 2);
    EXPECT_EQ(retry.validFacts, 1);
    std::string item;
    ASSERT_TRUE(buffer.tryGet(item));
    EXPECT_EQ(json::parse(item)["properties"]["valid_from"], "2004-01-01");
    EXPECT_FALSE(buffer.tryGet(item));
}
