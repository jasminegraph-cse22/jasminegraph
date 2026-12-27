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

#include "../../../src/nativestore/NodeManager.h"
#include "../../../src/temporalrag/answer/AnswerContext.h"
#include "../../../src/temporalrag/answer/TemporalLLMClient.h"
#include "../../../src/temporalrag/coordinator/TemporalRagCoordinator.h"
#include "../../../src/temporalrag/retrieval/TemporalRetriever.h"
#include "gtest/gtest.h"

using json = nlohmann::json;

namespace {

FactRecord fact(const std::string& o, std::optional<int32_t> from, std::optional<int32_t> to, DatePrecision p) {
    FactRecord f;
    f.subject = "Radio City";
    f.predicate = "launched in";
    f.object = o;
    f.validFrom = from;
    f.validTo = to;
    f.fromPrecision = f.toPrecision = p;
    return f;
}

}  // namespace

TEST(AnswerContextTest, FormatsTimeAtStoredPrecision) {
    const int32_t d = TemporalDate::dayNumber(2006, 7, 7);
    EXPECT_EQ(AnswerContext::formatTime(fact("Chennai", d, d, DatePrecision::DAY)), "7 July 2006");
    EXPECT_EQ(AnswerContext::formatTime(fact("Hyderabad", TemporalDate::dayNumber(2006, 3, 1),
                                             TemporalDate::dayNumber(2006, 3, 31), DatePrecision::MONTH)),
              "March 2006");
    EXPECT_EQ(AnswerContext::formatTime(fact("Mumbai", TemporalDate::dayNumber(2004, 1, 1),
                                             TemporalDate::dayNumber(2004, 12, 31), DatePrecision::YEAR)),
              "2004");
    EXPECT_EQ(AnswerContext::formatTime(fact("X", TemporalDate::dayNumber(2001, 1, 1),
                                             TemporalDate::dayNumber(2003, 12, 31), DatePrecision::YEAR)),
              "2001 to 2003");
    EXPECT_EQ(AnswerContext::formatTime(fact("X", d, std::nullopt, DatePrecision::DAY)),
              "from 7 July 2006 (end not given)");
    EXPECT_EQ(AnswerContext::formatTime(fact("X", std::nullopt, d, DatePrecision::DAY)),
              "until 7 July 2006 (start not given)");
    EXPECT_EQ(AnswerContext::formatTime(fact("X", std::nullopt, std::nullopt, DatePrecision::DAY)), "no date");

    FactRecord f = fact("Chennai", d, d, DatePrecision::DAY);
    f.timeText = "7 July 2006";
    EXPECT_EQ(AnswerContext::formatFact(3, f),
              "[3] 7 July 2006 | Radio City | launched in | Chennai | source time: \"7 July 2006\"");
}

TEST(AnswerContextTest, PromptListsDatedFactsOldestFirst) {
    const std::vector<FactRecord> ranked = {
        fact("Owner", std::nullopt, std::nullopt, DatePrecision::DAY),
        fact("Chennai", TemporalDate::dayNumber(2006, 7, 7), TemporalDate::dayNumber(2006, 7, 7), DatePrecision::DAY),
        fact("Bengaluru", TemporalDate::dayNumber(2001, 1, 1), TemporalDate::dayNumber(2001, 12, 31),
             DatePrecision::YEAR)};
    const TemporalQuestion q = TemporalQuestion::parse("Which city was first?", 0);
    const auto ordered = AnswerContext::displayOrder(ranked, q);
    ASSERT_EQ(ordered.size(), 3u);
    EXPECT_EQ(ordered[0].object, "Bengaluru");
    EXPECT_EQ(ordered[1].object, "Chennai");
    EXPECT_EQ(ordered[2].object, "Owner");

    const std::string prompt = AnswerContext::buildPrompt("Which city was first?", q, ordered);
    const size_t dated = prompt.find("Facts with a time (oldest first):\n[1] 2001 | Radio City");
    const size_t undated = prompt.find("Facts without a time:\n[3] no date");
    EXPECT_NE(dated, std::string::npos);
    EXPECT_NE(undated, std::string::npos);
    EXPECT_LT(dated, undated);
    EXPECT_NE(prompt.find("Question time: no time limit, earliest first"), std::string::npos);
    EXPECT_EQ(prompt.substr(prompt.size() - 7), "Answer:");

    const std::string empty = AnswerContext::buildPrompt("Who?", TemporalQuestion::parse("Who?", 0), {});
    EXPECT_NE(empty.find("Facts: (none)"), std::string::npos);
}

TEST(AnswerContextTest, DatedQuestionSplitsFactsByQuestionTime) {
    const auto day = [](int y, int m, int d) { return TemporalDate::dayNumber(y, m, d); };
    const std::vector<FactRecord> ranked = {
        fact("New Delhi", day(2003, 1, 1), std::nullopt, DatePrecision::YEAR),
        fact("Owner", std::nullopt, std::nullopt, DatePrecision::DAY),
        fact("Chennai", day(2006, 7, 7), day(2006, 7, 7), DatePrecision::DAY),
        fact("Hyderabad", day(2006, 3, 1), day(2006, 3, 31), DatePrecision::MONTH)};
    const std::string question = "Which cities did Radio City launch in 2006?";
    const TemporalQuestion q = TemporalQuestion::parse(question, 0);
    EXPECT_TRUE(AnswerContext::insideQuestionTime(ranked[3], q));
    EXPECT_FALSE(AnswerContext::insideQuestionTime(ranked[0], q));  // "since 2003" holds in 2006, began earlier

    const auto ordered = AnswerContext::displayOrder(ranked, q);
    ASSERT_EQ(ordered.size(), 4u);
    EXPECT_EQ(ordered[0].object, "Hyderabad");
    EXPECT_EQ(ordered[1].object, "Chennai");
    EXPECT_EQ(ordered[2].object, "New Delhi");
    EXPECT_EQ(ordered[3].object, "Owner");

    const std::string prompt = AnswerContext::buildPrompt(question, q, ordered);
    EXPECT_NE(prompt.find("Facts dated inside the question time (oldest first):\n[1] March 2006 |"), std::string::npos);
    EXPECT_NE(prompt.find("Facts dated outside the question time (they began earlier and may still hold):\n"
                          "[3] from 2003 (end not given) |"),
              std::string::npos);
    EXPECT_NE(prompt.find("Facts without a time:\n[4] no date"), std::string::npos);
    // The question is repeated last, right before "Answer:".
    EXPECT_NE(prompt.rfind("Question: " + question), prompt.find("Question: " + question));

    // "now" questions do not split: every dated fact may answer them.
    const TemporalQuestion now = TemporalQuestion::parse("Who is the CEO now?", day(2026, 12, 27));
    EXPECT_FALSE(AnswerContext::insideQuestionTime(ranked[0], now));
    EXPECT_EQ(AnswerContext::displayOrder(ranked, now)[0].object, "New Delhi");
}

TEST(AnswerContextTest, CitedFacts) {
    EXPECT_EQ(AnswerContext::citedFacts("Bengaluru, in 2001 [2][1][2] and [9].", 3),
              (std::vector<size_t>{2, 1}));
    EXPECT_TRUE(AnswerContext::citedFacts("Not found in the graph.", 3).empty());
    EXPECT_TRUE(AnswerContext::citedFacts("[0] [99999]", 3).empty());
}

TEST(TemporalLLMClientTest, RequestsAndResponses) {
    EXPECT_EQ(TemporalLLMClient::requestUrl("http://ollama:11434", "ollama"), "http://ollama:11434/api/generate");
    EXPECT_EQ(TemporalLLMClient::requestUrl("http://v:8000", "vllm"), "http://v:8000/v1/chat/completions");
    EXPECT_EQ(TemporalLLMClient("ollama:11434:1", "ollama", "m").baseUrl(), "http://ollama:11434");

    const json body = json::parse(TemporalLLMClient::requestBody("ollama", "gemma3:4b", "Q"));
    EXPECT_FALSE(body["stream"].get<bool>());
    EXPECT_EQ(body["prompt"], "Q");

    EXPECT_EQ(TemporalLLMClient::parseResponse("ollama", "{\"response\":\" Bengaluru [1]\\n\",\"done\":true}")
                  .value_or("?"),
              "Bengaluru [1]");
    EXPECT_EQ(TemporalLLMClient::parseResponse("vllm", "{\"choices\":[{\"message\":{\"content\":\"Mumbai\"}}]}")
                  .value_or("?"),
              "Mumbai");
    EXPECT_FALSE(TemporalLLMClient::parseResponse("vllm", "{\"choices\":[{\"text\":\"x\"}]}").has_value());
    EXPECT_FALSE(TemporalLLMClient::parseResponse("vllm", "{\"choices\":[1]}").has_value());
    EXPECT_FALSE(TemporalLLMClient::parseResponse("ollama", "{\"error\":\"model not found\"}").has_value());
    EXPECT_FALSE(TemporalLLMClient::parseResponse("ollama", "<html>").has_value());
}

TEST(TemporalRetrieverTest, NeverTruncatesAPartition) {
    // NodeManager truncates every store file unless openMode is "app".
    const GraphConfig gc = TemporalRetriever::readOnlyConfig(4, 1);
    EXPECT_EQ(gc.openMode, NodeManager::FILE_MODE);
    EXPECT_EQ(gc.graphID, 4u);
    EXPECT_EQ(gc.partitionID, 1u);
    EXPECT_GT(gc.maxLabelSize, 0u);

    const auto files = TemporalRetriever::requiredFiles("/data", 4, 1);
    ASSERT_EQ(files.size(), 8u);
    EXPECT_EQ(files[0], "/data/g4_p1_nodes.db");
    for (const auto& f : files) EXPECT_EQ(f.rfind("/data/g4_p1_", 0), 0u) << f;
}

TEST(TemporalRetrieverTest, MissingPartitionIsAnErrorNotACrash) {
    const json result = TemporalRetriever::retrieve(987654, 0, "When did Radio City launch?");
    ASSERT_TRUE(result.contains("error"));
    EXPECT_EQ(result["partition"], 0);
}

TEST(TemporalCoordinatorTest, AskWorkerReportsUnreachableWorker) {
    const json reply = TemporalRagCoordinator::askWorker("user@127.0.0.1", 1, json{{"graph_id", 1}});
    ASSERT_TRUE(reply.contains("error"));
    EXPECT_NE(reply["error"].get<std::string>().find("cannot connect"), std::string::npos);
}

TEST(TemporalCoordinatorTest, PartitionsGoToTheWorkerThatHoldsThem) {
    using E = TemporalRagCoordinator::Endpoint;
    const std::vector<E> workers = {{"w0", 7780}, {"w1", 7782}};
    const std::vector<E> fallback = {{"w0", 7780}, {"w1", 7782}};
    // Construction put p0 on w1 and p1 on w0: the CPU-ordered fallback would ask the wrong workers.
    auto owners = TemporalRagCoordinator::routePartitions(2, workers, {{1}, {0}}, fallback);
    ASSERT_EQ(owners.size(), 2u);
    EXPECT_EQ(owners[0].host, "w1");
    EXPECT_EQ(owners[1].host, "w0");
    // Nobody holds p1 (restart): it falls back; bad partition numbers are ignored.
    owners = TemporalRagCoordinator::routePartitions(2, workers, {{}, {0, 7, -1}}, fallback);
    EXPECT_EQ(owners[0].host, "w1");
    EXPECT_EQ(owners[1].host, "w1");
    // No fallback either: the partition has no worker.
    owners = TemporalRagCoordinator::routePartitions(2, workers, {{}, {}}, {});
    EXPECT_TRUE(owners[0].host.empty());
}

TEST(TemporalRetrieverTest, HeldPartitionsReadsStoreKeys) {
    auto* any = reinterpret_cast<JasmineGraphIncrementalLocalStore*>(0x1);  // only compared with null
    const TemporalRetriever::StoreMap stores = {
        {"5_0", any}, {"5_1", any}, {"55_2", any}, {"5_x", any}, {"5_3", nullptr}, {"6_4", any}};
    EXPECT_EQ(TemporalRetriever::heldPartitions(stores, 5), (std::vector<int>{0, 1}));
    EXPECT_TRUE(TemporalRetriever::heldPartitions(stores, 7).empty());
}
