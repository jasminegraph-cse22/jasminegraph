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

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

/**
 * State an incremental update of a temporal graph continues from. KG construction resolves entities to numeric
 * node IDs and places edges with Fennel, both in memory for one run only, so a second run into the same graph
 * would hand out node IDs from 0 again (overwriting existing nodes' properties in the native store) and place
 * known entities blind. The seed is read back from the partitions (TemporalRetriever::seedDump) before the run.
 */
struct TemporalGraphSeed {
    std::unordered_map<std::string, long> nodeKeys;  // TemporalFact::nodeKey(name) -> node ID
    std::unordered_map<std::string, long> edgeKeys;  // TemporalFact::edgeKey(...) -> edge ID (facts already stored)
    unsigned int nextNodeId = 0;
    unsigned int nextEdgeId = 0;
    std::vector<std::vector<std::pair<std::string, std::string>>> partitionEdges;  // local edges by partition

    /** Adds one partition's seedDump reply. Returns the error to report, or nullopt. */
    std::optional<std::string> add(int partition, const nlohmann::json& dump);

    /**
     * Asks owners[p] for partition p, for every p < owners.size(). Any failure fails the whole load: an update
     * from a partial seed would reuse node IDs.
     */
    static std::optional<std::string> load(int graphId, const std::vector<std::pair<std::string, int>>& owners,
                                           TemporalGraphSeed* seed);
};
