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
#include <utility>
#include <vector>

#include "../../../src/temporalrag/coordinator/TemporalRagCoordinator.h"
#include "../../../src/temporalrag/plan/TemporalPlanner.h"
#include "../../../src/temporalrag/retrieval/TemporalRetriever.h"
#include "gtest/gtest.h"

using json = nlohmann::json;

TEST(TemporalPlannerTest, DecomposedPlanKeepsTheQuestionFirst) {
    const std::string q = "Which started first, Mumbai or Chennai?";
    const auto plan = TemporalPlanner::parsePlan(
        "```json\n{\"plan\": \"DECOMPOSED\", "
        "\"objectives\": [\"Radio City in Mumbai\", \"Radio City in Chennai\"]}\n```",
        q);
    EXPECT_TRUE(plan.decomposed);
    EXPECT_EQ(plan.objectives, (std::vector<std::string>{q, "Radio City in Mumbai", "Radio City in Chennai"}));
}

TEST(TemporalPlannerTest, AnythingUnusableIsDirect) {
    const std::string q = "Who is the CEO?";
    for (const std::string& reply : {std::string(""), std::string("no json here"), std::string("{\"plan\": 5}"),
                                     std::string("{\"plan\": \"DIRECT\", \"objectives\": [\"x\"]}"),
                                     std::string("{\"plan\": \"DECOMPOSED\", \"objectives\": \"x\"}"),
                                     std::string("{\"plan\": \"DECOMPOSED\", "
                                                 "\"objectives\": [1, \"\", \"who is the CEO?\"]}"),
                                     std::string("{broken")}) {
        const auto plan = TemporalPlanner::parsePlan(reply, q);
        EXPECT_FALSE(plan.decomposed) << reply;
        EXPECT_EQ(plan.objectives, (std::vector<std::string>{q})) << reply;
    }
}

TEST(TemporalPlannerTest, CapsObjectivesAndDropsDuplicates) {
    const auto plan = TemporalPlanner::parsePlan(
        "{\"plan\":\"DECOMPOSED\",\"objectives\":[\"a\",\"A\",\"b\",\"" + std::string(300, 'x') + "\",\"c\",\"d\"]}",
        "q");
    EXPECT_EQ(plan.objectives, (std::vector<std::string>{"q", "a", "b", "c"}));
    EXPECT_NE(TemporalPlanner::buildPrompt("Who?").find("Question: Who?"), std::string::npos);
}

TEST(TemporalCoordinatorTest, CutEdgeFarNodesGoToTheOtherPartitions) {
    const std::vector<std::pair<int, json>> facts = {
        {0, json{{"subject", "a"}, {"far_node", "17"}}},
        {0, json{{"subject", "b"}}},  // a local fact: nothing to expand
        {1, json{{"subject", "c"}, {"far_node", "3"}}},
        {0, json{{"subject", "d"}, {"far_node", "17"}}},  // same node twice
        {1, json{{"subject", "e"}, {"far_node", 5}}}};   // not a string: ignored
    const auto targets = TemporalRagCoordinator::expansionTargets(facts, 3);
    ASSERT_EQ(targets.size(), 3u);
    EXPECT_EQ(targets.at(0), (std::vector<std::string>{"3"}));
    EXPECT_EQ(targets.at(1), (std::vector<std::string>{"17"}));
    EXPECT_EQ(targets.at(2), (std::vector<std::string>{"17", "3"}));

    std::vector<std::pair<int, json>> many;
    for (int i = 0; i < 50; i++) many.push_back({0, json{{"far_node", std::to_string(i)}}});
    EXPECT_EQ(TemporalRagCoordinator::expansionTargets(many, 2).at(1).size(), TemporalRetriever::MAX_EXPAND_NODES);
    EXPECT_TRUE(TemporalRagCoordinator::expansionTargets({}, 2).empty());
}

TEST(TemporalCoordinatorTest, SharedEntitiesAreExpandedMostSimilarFirst) {
    // KG graphs have no cut edges: an entity copied into several partitions keeps its node ID in each.
    const std::vector<std::pair<int, json>> facts = {
        {0, json{{"subject_id", "4"}, {"object_id", "9"}, {"node_sim", 0.2}}},
        {1, json{{"subject_id", "7"}, {"object_id", "4"}, {"node_sim", 0.9}}},
        {0, json{{"subject_id", "4"}, {"object_id", 9}}}};  // not a string: only "4", already queued
    const auto targets = TemporalRagCoordinator::expansionTargets(facts, 2);
    ASSERT_EQ(targets.size(), 2u);
    EXPECT_EQ(targets.at(0), (std::vector<std::string>{"7", "4"}));
    EXPECT_EQ(targets.at(1), (std::vector<std::string>{"4", "9"}));

    std::vector<std::pair<int, json>> many;
    for (int i = 0; i < 30; i++) many.push_back({0, json{{"subject_id", std::to_string(i)}, {"node_sim", i / 100.0}}});
    const auto capped = TemporalRagCoordinator::expansionTargets(many, 2).at(1);
    ASSERT_EQ(capped.size(), TemporalRetriever::MAX_EXPAND_NODES);
    EXPECT_EQ(capped.front(), "29");  // the most similar fact's nodes win the beam
}
