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

#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>
#include <string>
#include <vector>

#include "../../metadb/SQLiteDBInterface.h"
#include "../query/TemporalRanker.h"

class JobScheduler;
class PerformanceSQLiteDBInterface;

/**
 * Master side of the temporal GraphRAG commands. Runs on the telnet session's own thread.
 *
 *   tgraphrag: question -> facts from every partition -> time filter and ranking -> answer model -> answer
 *   tfacts:    the same without the answer model; prints the ranked facts and their scores
 */
class TemporalRagCoordinator {
 public:
    static constexpr const char* WORKER_COMMAND = "initiate-temporal-retrieve";
    static constexpr const char* ENGINE_PREFIX = "temporal-";
    static constexpr int WORKER_TIMEOUT_SECONDS = 200;

    /** Reads the prompts, then runs the question as a GQSM job (TemporalGraphRagExecutor), like graphrag. */
    static void tgraphragCommand(int connFd, SQLiteDBInterface* sqlite, PerformanceSQLiteDBInterface* perfSqlite,
                                 JobScheduler* jobScheduler, const std::string& masterIP, int numberOfPartitions,
                                 bool canCalibrate, bool* loopExit);

    /**
     * The body of one tgraphrag job: plan, retrieve (two rounds), rank, answer. Writes the reply lines to connFd,
     * but not "done" (the frontend writes it). Returns an error message, or "" on success.
     */
    static std::string answer(int connFd, SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions,
                              const std::string& question, const std::string& runner, const std::string& engine,
                              const std::string& model);
    static void tfactsCommand(int connFd, SQLiteDBInterface* sqlite, int numberOfPartitions, bool* loopExit);

    struct Retrieval {
        std::vector<FactRecord> facts;
        std::vector<std::string> warnings;
        size_t expandedFacts = 0;  // facts found by the cross-partition round
    };

    struct Endpoint {
        std::string host;
        int port;
    };

    /**
     * Retrieves every question (plan objective) from every partition, all in parallel, then expands cut edges in a
     * second round. Each partition goes to the worker that holds it. KG construction does not record which
     * worker built which partition, and JasmineGraphServer::getWorkers orders workers by current CPU load, so the
     * owner is found by asking every worker ("holds"). A partition no worker holds (e.g. after a restart) goes to
     * getWorkers(n)[p], which reads it from disk.
     */
    static Retrieval retrieveAll(SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions,
                                 const std::vector<std::string>& questions);

    /** Partition -> worker that holds it (see retrieveAll). */
    static std::vector<Endpoint> findOwners(SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions);

    /**
     * Second retrieval round: the endpoints of every fact ("subject_id", "object_id", and "far_node" of a cut
     * edge) are sent to every other partition, facts with the highest node_sim first, at most
     * TemporalRetriever::MAX_EXPAND_NODES per partition, each node once.
     */
    static std::map<int, std::vector<std::string>> expansionTargets(
        const std::vector<std::pair<int, nlohmann::json>>& factsByPartition, int numberOfPartitions);

    /** Every registered worker (metadb worker table); getWorkers(n) when the table is empty. */
    static std::vector<Endpoint> allWorkers(SQLiteDBInterface* sqlite, int numberOfPartitions);

    /** Partition -> worker. owners[p] is the holder if any worker reported p, else fallback[p]. */
    static std::vector<Endpoint> routePartitions(int numberOfPartitions, const std::vector<Endpoint>& workers,
                                                 const std::vector<std::vector<int>>& held,
                                                 const std::vector<Endpoint>& fallback);

    /**
     * Asks every worker to save the FAISS indexes of the graph's partitions it holds, once the queued embeddings
     * are done. Called when a build or update ends, so the vectors survive a worker restart.
     */
    static void persistVectors(SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions);

    /** held[w]: the partitions of the graph loaded on workers[w] (asked in parallel; unreachable -> none). */
    static std::vector<std::vector<int>> askHolds(const std::vector<Endpoint>& workers, int graphId);

    /**
     * Partition -> worker for an incremental update or resume of a temporal graph. Unlike retrieval there is no
     * fallback: the new edges of partition p must reach the worker whose store holds p (it has the open store and
     * the vectors), so a partition no live worker holds is an error. Also refuses a partition count change.
     */
    static std::optional<std::string> updateOwners(SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions,
                                                   std::vector<std::pair<std::string, int>>* owners);

    /** The pure part of updateOwners: every partition must have a holder. */
    static std::optional<std::string> strictOwners(int graphId, int numberOfPartitions,
                                                   const std::vector<Endpoint>& workers,
                                                   const std::vector<std::vector<int>>& held,
                                                   std::vector<std::pair<std::string, int>>* owners);

    /** One request to one worker. Returns {"error": "..."} instead of throwing. */
    static nlohmann::json askWorker(const std::string& host, int port, const nlohmann::json& request);

    /** nullopt if the graph can be queried; otherwise the message to show. Sets *graphId on success. */
    static std::optional<std::string> checkGraph(SQLiteDBInterface* sqlite, const std::string& graphIdText,
                                                 int* graphId);

    /**
     * Makes sure graph.inference_engine exists. It is in ddl/metadb.sql, but a metadb created before the
     * knowledge-graph columns were added lacks it, and every temporal command depends on it.
     */
    static bool ensureEngineColumn(SQLiteDBInterface* sqlite);

    /** Today's day number (local time), for "now"/"currently". */
    static int32_t today();
};
