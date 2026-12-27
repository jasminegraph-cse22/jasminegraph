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

#include "TemporalGraphSeed.h"

#include <algorithm>

#include "../coordinator/TemporalRagCoordinator.h"
#include "../extraction/TemporalFact.h"

using json = nlohmann::json;

namespace {

std::optional<long> nodeId(const json& value) {
    if (!value.is_string()) return std::nullopt;
    const std::string text = value.get<std::string>();
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    return std::stol(text);
}

}  // namespace

std::optional<std::string> TemporalGraphSeed::add(int partition, const json& dump) {
    const std::string where = "partition " + std::to_string(partition) + ": ";
    if (dump.contains("error")) return where + dump["error"].dump();
    if (!dump.contains("nodes") || !dump["nodes"].is_array() || !dump.contains("edges") ||
        !dump["edges"].is_array()) {
        return where + "malformed seed reply";
    }
    for (const json& node : dump["nodes"]) {
        if (!node.is_array() || node.size() != 2) return where + "malformed node";
        const auto id = nodeId(node[0]);
        if (!id) return where + "node ID is not a number: " + node[0].dump();
        nextNodeId = std::max(nextNodeId, static_cast<unsigned int>(*id) + 1);
        const std::string name = node[1].is_string() ? node[1].get<std::string>() : "";
        const std::string key = TemporalFact::nodeKey(name);
        // An entity is copied into every partition its edges went to, always under the same ID.
        if (!key.empty()) nodeKeys.emplace(key, *id);
    }
    if (partitionEdges.size() <= static_cast<size_t>(partition)) partitionEdges.resize(partition + 1);
    for (const json& edge : dump["edges"]) {
        if (!edge.is_array() || edge.size() < 2 || !edge[0].is_string() || !edge[1].is_string()) continue;
        partitionEdges[partition].emplace_back(edge[0].get<std::string>(), edge[1].get<std::string>());
        if (edge.size() >= 4 && edge[2].is_string() && !edge[2].get<std::string>().empty()) {
            const auto id = nodeId(edge[3]);  // the same numeric-string rule as node IDs
            edgeKeys.emplace(edge[2].get<std::string>(), id ? *id : -1);
        }
    }
    const long maxEdgeId = dump.value("max_edge_id", -1L);
    if (maxEdgeId >= 0) nextEdgeId = std::max(nextEdgeId, static_cast<unsigned int>(maxEdgeId) + 1);
    return std::nullopt;
}

std::optional<std::string> TemporalGraphSeed::load(int graphId, const std::vector<std::pair<std::string, int>>& owners,
                                                   TemporalGraphSeed* seed) {
    for (size_t p = 0; p < owners.size(); p++) {
        const json reply = TemporalRagCoordinator::askWorker(
            owners[p].first, owners[p].second,
            json{{"op", "seed"}, {"graph_id", graphId}, {"partition_id", static_cast<int>(p)}});
        if (auto error = seed->add(static_cast<int>(p), reply)) return error;
    }
    return std::nullopt;
}
