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

#include <cstddef>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "../../nativestore/NodeManager.h"

/**
 * Worker side of the temporal GraphRAG: finds facts in one partition of the native store that are close to a
 * question, by seeding from the node FAISS index and walking two hops over local and central relations.
 *
 * Read-only by construction:
 *  - all partition files must already exist (NodeManager would create missing ones);
 *  - the store is opened with openMode "app" (any other value truncates every file);
 *  - NodeManager::close() is never called (it rewrites the index files); the thread's file handles are
 *    closed directly instead;
 *  - nothing is added to either FAISS index.
 * Runs on the calling thread and never throws.
 */
class JasmineGraphIncrementalLocalStore;

class TemporalRetriever {
 public:
    static constexpr int SEED_K = 8;
    static constexpr double SEED_MIN_SIM = 0.35;
    static constexpr size_t MIN_SEEDS = 2;
    static constexpr size_t HOP2_NODES = 10;
    static constexpr size_t MAX_FACTS = 300;
    static constexpr size_t MAX_EXPAND_NODES = 20;  // beam width of the cross-partition round
    static constexpr size_t MAX_RELATIONS_PER_NODE = 5000;
    static constexpr int SOCKET_TIMEOUT_SECONDS = 180;
    static constexpr int PERSIST_TIMEOUT_SECONDS = 120;  // wait for queued embeddings before saving

    /** The worker's streaming stores, keyed "<graph>_<partition>" (JasmineGraphInstanceService::loadStreamingStore). */
    using StoreMap = std::map<std::string, JasmineGraphIncrementalLocalStore*>;

    /**
     * Handles one "initiate-temporal-retrieve" request on an accepted worker connection:
     *   {"op":"holds","graph_id":G}               -> {"partitions":[...]} loaded in this worker process
     *   {"graph_id":G,"partition_id":P,"question"} -> facts of partition P
     *   {"op":"expand",...,"nodes":[ids]}         -> facts around those nodes in partition P
     *   {"op":"seed","graph_id":G,"partition_id":P} -> seedDump(G, P), only from the worker that holds P
     *   {"op":"persist","graph_id":G}             -> saves the FAISS indexes of the partitions held here
     *                                               {"saved":[...],"timed_out":[...]}
     * A partition's vectors live in the memory of the worker that built it (they reach disk only when a process
     * exits), so the master must send each partition to the worker that holds it.
     */
    static void serve(int connFd, const StoreMap& stores);

    /**
     * What an incremental update needs to continue a partition: {"partition":p, "nodes":[[id, name], ...],
     * "edges":[[source id, destination id, TemporalFact::edgeKey, edge id], ...] (local relations), "max_edge_id":n (largest numeric edge "id", local or central; -1 if none)}.
     */
    static nlohmann::json seedDump(int graphId, int partitionId);

    /** Partitions of the graph that are loaded in this worker process. */
    static std::vector<int> heldPartitions(const StoreMap& stores, int graphId);

    /** {"partition":p,"facts":[...]} or {"partition":p,"error":"..."}. */
    /**
     * Facts of one partition near the question. With expandNodes, the walk starts from those node IDs (hop 2)
     * instead of vector-search seeds: the master's second round for nodes reached over other partitions' cut edges.
     */
    static nlohmann::json retrieve(int graphId, int partitionId, const std::string& question, bool heldHere = false,
                                   const std::vector<std::string>* expandNodes = nullptr);

    /** The partition files that must exist before the store is opened. */
    static std::vector<std::string> requiredFiles(const std::string& dataFolder, int graphId, int partitionId);

    /** GraphConfig that opens an existing partition without truncating it. */
    static GraphConfig readOnlyConfig(int graphId, int partitionId);
};
