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

#include "../../../src/partitioner/stream/Partitioner.h"
#include "../../../src/temporalrag/coordinator/TemporalRagCoordinator.h"
#include "../../../src/temporalrag/extraction/TemporalFact.h"
#include "../../../src/temporalrag/update/TemporalGraphSeed.h"
#include "gtest/gtest.h"

using json = nlohmann::json;

TEST(TemporalUpdateTest, NodeKeyIsTheKeyTheExtractorEmits) {
    const json fact = {{"s", "Radio City"}, {"s_type", "Organization"}, {"p", "launched in"}, {"o", "Chennai"},
                       {"o_type", "City"}, {"time_type", "none"}, {"from", ""}, {"to", ""}};
    const auto edge = TemporalFact::toEdgeJson(fact);
    ASSERT_TRUE(edge.has_value());
    EXPECT_EQ((*edge)["source"]["id"], TemporalFact::nodeKey("Radio City"));
    EXPECT_EQ((*edge)["destination"]["id"], TemporalFact::nodeKey("Chennai"));
    // The store keeps the display name; the key must not depend on case or spacing.
    EXPECT_EQ(TemporalFact::nodeKey("radio  CITY"), TemporalFact::nodeKey("Radio City"));
}

TEST(TemporalUpdateTest, SeedContinuesAfterTheLargestIds) {
    TemporalGraphSeed seed;
    // json::array() throughout: a braced list of [string, x] pairs would be read as an object.
    auto pairs = [](std::vector<std::pair<std::string, std::string>> items) {
        json out = json::array();
        for (const auto& [a, b] : items) out.push_back(json::array({a, b}));
        return out;
    };
    EXPECT_FALSE(seed.add(0, json{{"nodes", pairs({{"0", "Radio City"}, {"4", "Chennai"}})},
                                  {"edges", pairs({{"0", "4"}})}, {"max_edge_id", 7}}));
    // The same entity copied into another partition carries the same ID.
    EXPECT_FALSE(seed.add(1, json{{"nodes", pairs({{"0", "Radio City"}, {"9", "Mumbai"}})},
                                  {"edges", pairs({{"0", "9"}})}, {"max_edge_id", 3}}));
    EXPECT_EQ(seed.nextNodeId, 10u);
    EXPECT_EQ(seed.nextEdgeId, 8u);
    EXPECT_EQ(seed.nodeKeys.at(TemporalFact::nodeKey("Radio City")), 0);
    EXPECT_EQ(seed.nodeKeys.at(TemporalFact::nodeKey("Mumbai")), 9);
    ASSERT_EQ(seed.partitionEdges.size(), 2u);
    EXPECT_EQ(seed.partitionEdges[1], (std::vector<std::pair<std::string, std::string>>{{"0", "9"}}));
}

TEST(TemporalUpdateTest, AnyBadPartitionFailsTheSeed) {
    TemporalGraphSeed seed;
    EXPECT_TRUE(seed.add(0, json{{"partition", 0}, {"error", "partition is not loaded on this worker"}}));
    EXPECT_TRUE(seed.add(0, json{{"nodes", json::array()}}));  // no edges
    EXPECT_TRUE(seed.add(0, json{{"nodes", json::array({json::array({"radio-city", "Radio City"})})},
                                 {"edges", json::array()}}));
}

TEST(TemporalUpdateTest, UpdateNeedsALiveHolderForEveryPartition) {
    using Endpoint = TemporalRagCoordinator::Endpoint;
    const std::vector<Endpoint> workers = {{"w0", 7780}, {"w1", 7782}};
    std::vector<std::pair<std::string, int>> owners;
    EXPECT_FALSE(TemporalRagCoordinator::strictOwners(5, 2, workers, {{1}, {0}}, &owners));
    EXPECT_EQ(owners, (std::vector<std::pair<std::string, int>>{{"w1", 7782}, {"w0", 7780}}));
    const auto error = TemporalRagCoordinator::strictOwners(5, 2, workers, {{1}, {}}, &owners);
    ASSERT_TRUE(error);
    EXPECT_NE(error->find("partition 0 of graph 5"), std::string::npos);
}

TEST(TemporalUpdateTest, SeededPartitionerKeepsKnownEntitiesTogether) {
    // Two equally full partitions, so Fennel's balance term is the same for both and neighbours decide.
    Partitioner seeded(2, 1, spt::FENNEL, nullptr, true);
    for (const auto& [a, b] : std::vector<std::pair<std::string, std::string>>{{"10", "11"}, {"12", "13"},
                                                                               {"14", "15"}}) {
        seeded.seedEdge({a, b}, 0);
    }
    for (const auto& [a, b] : std::vector<std::pair<std::string, std::string>>{{"1", "2"}, {"3", "4"}, {"5", "6"}}) {
        seeded.seedEdge({a, b}, 1);
    }
    seeded.seedEdge({"7", "8"}, 7);                      // out of range: ignored
    EXPECT_EQ(seeded.addEdge({"2", "1"})[0].second, 1);  // both endpoints already in partition 1
    EXPECT_EQ(seeded.addEdge({"3", "99"})[0].second, 1);  // a known entity draws its new edge to its partition
    EXPECT_EQ(seeded.addEdge({"12", "98"})[0].second, 0);
}
