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

#include "TemporalRagCoordinator.h"

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <set>
#include <sstream>
#include <thread>

#include "../../frontend/JasmineGraphFrontEnd.h"
#include "../../frontend/JasmineGraphFrontEndProtocol.h"
#include "../../frontend/core/common/JasmineGraphFrontendCommon.h"
#include "../../frontend/core/scheduler/JobScheduler.h"
#include "../../server/JasmineGraphServer.h"
#include "../../util/Conts.h"
#include "../../util/logger/Logger.h"
#include "../answer/AnswerContext.h"
#include "../answer/TemporalLLMClient.h"
#include "../common/TextUtil.h"
#include "../common/WireFormat.h"
#include "../plan/TemporalPlanner.h"
#include "../query/TemporalQuestion.h"
#include "../retrieval/TemporalRetriever.h"

using json = nlohmann::json;

Logger temporal_coordinator_logger;

namespace {

bool writeLine(int connFd, const std::string& text) {
    const std::string line = text + "\r\n";
    return TemporalWire::sendAll(connFd, line.data(), line.size());
}

/** Writes a prompt and reads one reply line. nullopt when the client is gone. */
std::optional<std::string> ask(int connFd, const std::string& prompt) {
    if (!writeLine(connFd, prompt)) return std::nullopt;
    char buffer[FRONTEND_DATA_LENGTH + 1];
    std::memset(buffer, 0, sizeof(buffer));
    const ssize_t n = read(connFd, buffer, FRONTEND_DATA_LENGTH);
    if (n <= 0) return std::nullopt;
    return TemporalText::trim(std::string(buffer, static_cast<size_t>(n)));
}

void finish(int connFd, const std::string& error = "") {
    if (!error.empty()) writeLine(connFd, "Error: " + error);
    writeLine(connFd, DONE);
}

std::string score(double value) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << value;
    return out.str();
}

/** Reads graph ID and question; returns false (and finishes the reply) if anything is wrong. */
bool readGraphAndQuestion(int connFd, SQLiteDBInterface* sqlite, bool* loopExit, int* graphId,
                          std::string* question) {
    auto graphIdText = ask(connFd, "Graph ID:");
    if (!graphIdText) {
        *loopExit = true;
        return false;
    }
    if (auto error = TemporalRagCoordinator::checkGraph(sqlite, *graphIdText, graphId)) {
        finish(connFd, *error);
        return false;
    }
    auto q = ask(connFd, "Input natural language query:");
    if (!q) {
        *loopExit = true;
        return false;
    }
    if (q->empty()) {
        finish(connFd, "the question is empty");
        return false;
    }
    *question = *q;
    return true;
}

}  // namespace

int32_t TemporalRagCoordinator::today() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_r(&now, &local);
    return TemporalDate::dayNumber(local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
}

bool TemporalRagCoordinator::ensureEngineColumn(SQLiteDBInterface* sqlite) {
    auto hasColumn = [sqlite]() {
        for (const auto& row : sqlite->runSelect("PRAGMA table_info(graph);")) {
            for (const auto& [column, value] : row) {
                if (column == "name" && value == "inference_engine") return true;
            }
        }
        return false;
    };
    if (hasColumn()) return true;
    temporal_coordinator_logger.warn("metadb graph table has no inference_engine column; adding it (ddl/metadb.sql)");
    sqlite->runUpdate("ALTER TABLE graph ADD COLUMN inference_engine VARCHAR(50);");
    return hasColumn();
}

std::optional<std::string> TemporalRagCoordinator::checkGraph(SQLiteDBInterface* sqlite,
                                                              const std::string& graphIdText, int* graphId) {
    if (graphIdText.empty() || graphIdText.size() > 9 ||
        graphIdText.find_first_not_of("0123456789") != std::string::npos) {
        return "graph ID must be a number";
    }
    const int id = std::stoi(graphIdText);
    if (!ensureEngineColumn(sqlite)) return "the metadb graph table has no inference_engine column";
    const auto rows = sqlite->runSelect(
        "SELECT graph_status_idgraph_status, inference_engine FROM graph WHERE idgraph = " + std::to_string(id) +
        ";");
    if (rows.empty() || rows[0].size() < 2) return "graph " + std::to_string(id) + " not found";
    const std::string status = rows[0][0].second;
    const std::string engine = rows[0][1].second;
    if (!TemporalText::startsWith(engine, ENGINE_PREFIX)) {
        return "graph " + std::to_string(id) + " was not built with tconstructkgl";
    }
    if (status != std::to_string(Conts::GRAPH_STATUS::OPERATIONAL)) {
        return "graph " + std::to_string(id) + " is not ready yet (status " + status + "); wait until lst shows op";
    }
    *graphId = id;
    return std::nullopt;
}

json TemporalRagCoordinator::askWorker(const std::string& hostIn, int port, const json& request) {
    std::string host = hostIn;
    if (host.find('@') != std::string::npos) host = host.substr(host.find('@') + 1);
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* addresses = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &addresses) != 0 || !addresses) {
        return json{{"error", "cannot resolve worker " + host}};
    }
    int fd = -1;
    for (addrinfo* a = addresses; a; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(addresses);
    if (fd < 0) return json{{"error", "cannot connect to worker " + host + ":" + std::to_string(port)}};

    json result;
    TemporalWire::setTimeouts(fd, WORKER_TIMEOUT_SECONDS);
    const std::string command = WORKER_COMMAND;
    char ack[64] = {0};
    if (!TemporalWire::sendAll(fd, command.data(), command.size())) {
        result = {{"error", "cannot send command to worker"}};
    } else if (recv(fd, ack, sizeof(ack) - 1, 0) <= 0 || TemporalText::trim(ack) != "ok") {
        result = {{"error", "worker did not accept the command (is it running the temporal build?)"}};
    } else if (!TemporalWire::sendFrame(fd, request.dump(-1, ' ', false, json::error_handler_t::replace))) {
        result = {{"error", "cannot send request to worker"}};
    } else if (auto reply = TemporalWire::recvFrame(fd)) {
        try {
            result = json::parse(*reply);
        } catch (const std::exception& e) {
            result = {{"error", std::string("unreadable reply from worker: ") + e.what()}};
        }
    } else {
        result = {{"error", "no reply from worker within " + std::to_string(WORKER_TIMEOUT_SECONDS) + " s"}};
    }
    close(fd);
    return result;
}

std::vector<TemporalRagCoordinator::Endpoint> TemporalRagCoordinator::allWorkers(SQLiteDBInterface* sqlite,
                                                                                 int numberOfPartitions) {
    std::vector<Endpoint> out;
    for (const auto& row : sqlite->runSelect("SELECT DISTINCT ip, server_port FROM worker;")) {
        if (row.size() < 2 || row[1].second.empty() ||
            row[1].second.find_first_not_of("0123456789") != std::string::npos) {
            continue;
        }
        out.push_back({row[0].second, std::stoi(row[1].second)});
    }
    if (out.empty()) {
        for (const auto& w : JasmineGraphServer::getWorkers(static_cast<size_t>(numberOfPartitions))) {
            out.push_back({w.hostname, w.port});
        }
    }
    return out;
}

std::vector<TemporalRagCoordinator::Endpoint> TemporalRagCoordinator::routePartitions(
    int numberOfPartitions, const std::vector<Endpoint>& workers, const std::vector<std::vector<int>>& held,
    const std::vector<Endpoint>& fallback) {
    std::vector<Endpoint> owners(static_cast<size_t>(std::max(numberOfPartitions, 0)), Endpoint{"", 0});
    std::vector<bool> found(owners.size(), false);
    for (size_t w = 0; w < workers.size() && w < held.size(); w++) {
        for (int p : held[w]) {
            if (p >= 0 && p < numberOfPartitions && !found[p]) {
                owners[p] = workers[w];
                found[p] = true;
            }
        }
    }
    for (size_t p = 0; p < owners.size(); p++) {
        if (!found[p] && p < fallback.size()) owners[p] = fallback[p];
    }
    return owners;
}

std::vector<std::vector<int>> TemporalRagCoordinator::askHolds(const std::vector<Endpoint>& workers, int graphId) {
    std::vector<std::vector<int>> held(workers.size());
    std::vector<std::thread> threads;
    for (size_t w = 0; w < workers.size(); w++) {
        threads.emplace_back([&, w]() {
            const json reply =
                askWorker(workers[w].host, workers[w].port, json{{"op", "holds"}, {"graph_id", graphId}});
            if (reply.contains("partitions") && reply["partitions"].is_array()) {
                for (const json& p : reply["partitions"]) {
                    if (p.is_number_integer()) held[w].push_back(p.get<int>());
                }
            }
        });
    }
    for (auto& t : threads) t.join();
    return held;
}

void TemporalRagCoordinator::persistVectors(SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions) {
    const std::vector<Endpoint> workers = allWorkers(sqlite, numberOfPartitions);
    std::vector<json> replies(workers.size());
    std::vector<std::thread> threads;
    for (size_t w = 0; w < workers.size(); w++) {
        threads.emplace_back([&, w]() {
            replies[w] = askWorker(workers[w].host, workers[w].port, json{{"op", "persist"}, {"graph_id", graphId}});
        });
    }
    for (auto& t : threads) t.join();
    for (size_t w = 0; w < workers.size(); w++) {
        temporal_coordinator_logger.info("Saved vectors of graph " + std::to_string(graphId) + " on " +
                                         workers[w].host + ":" + std::to_string(workers[w].port) + ": " +
                                         replies[w].dump(-1, ' ', false, json::error_handler_t::replace));
    }
}

std::optional<std::string> TemporalRagCoordinator::strictOwners(int graphId, int numberOfPartitions,
                                                                const std::vector<Endpoint>& workers,
                                                                const std::vector<std::vector<int>>& held,
                                                                std::vector<std::pair<std::string, int>>* owners) {
    owners->clear();
    for (const Endpoint& e : routePartitions(numberOfPartitions, workers, held, {})) {
        if (e.host.empty()) {
            return "partition " + std::to_string(owners->size()) + " of graph " + std::to_string(graphId) +
                   " is not loaded on any worker (was a worker restarted?); build the graph again with tconstructkgl";
        }
        owners->emplace_back(e.host, e.port);
    }
    return std::nullopt;
}

std::optional<std::string> TemporalRagCoordinator::updateOwners(SQLiteDBInterface* sqlite, int graphId,
                                                                int numberOfPartitions,
                                                                std::vector<std::pair<std::string, int>>* owners) {
    const auto rows =
        sqlite->runSelect("SELECT centralpartitioncount FROM graph WHERE idgraph = " + std::to_string(graphId) + ";");
    const std::string stored = (rows.empty() || rows[0].empty()) ? "" : rows[0][0].second;
    if (!stored.empty() && stored.find_first_not_of("0123456789") == std::string::npos && stored.size() < 6 &&
        std::stoi(stored) != numberOfPartitions) {
        return "graph " + std::to_string(graphId) + " has " + stored + " partitions but the cluster now uses " +
               std::to_string(numberOfPartitions);
    }
    const std::vector<Endpoint> workers = allWorkers(sqlite, numberOfPartitions);
    return strictOwners(graphId, numberOfPartitions, workers, askHolds(workers, graphId), owners);
}

std::vector<TemporalRagCoordinator::Endpoint> TemporalRagCoordinator::findOwners(SQLiteDBInterface* sqlite,
                                                                                 int graphId, int numberOfPartitions) {
    const std::vector<Endpoint> workers = allWorkers(sqlite, numberOfPartitions);
    const std::vector<std::vector<int>> held = askHolds(workers, graphId);
    std::vector<Endpoint> fallback;
    for (const auto& w : JasmineGraphServer::getWorkers(static_cast<size_t>(numberOfPartitions))) {
        fallback.push_back({w.hostname, w.port});
    }
    return routePartitions(numberOfPartitions, workers, held, fallback);
}

std::map<int, std::vector<std::string>> TemporalRagCoordinator::expansionTargets(
    const std::vector<std::pair<int, json>>& factsByPartition, int numberOfPartitions) {
    // The KG pipeline gives an entity one node ID in every partition it is copied into, so a node reached in
    // one partition may have more edges in the others. Most similar facts first: each partition takes at most
    // MAX_EXPAND_NODES nodes.
    struct Candidate {
        double score;
        int partition;
        std::string node;
    };
    std::vector<Candidate> candidates;
    for (const auto& [partition, fact] : factsByPartition) {
        const bool hasSim = fact.contains("node_sim") && fact["node_sim"].is_number();
        const double score = hasSim ? fact["node_sim"].get<double>() : 0.0;
        for (const char* key : {"far_node", "subject_id", "object_id"}) {
            if (fact.contains(key) && fact[key].is_string()) {
                candidates.push_back({score, partition, fact[key].get<std::string>()});
            }
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) { return a.score > b.score; });

    std::map<int, std::vector<std::string>> targets;
    std::map<int, std::set<std::string>> seen;
    for (const Candidate& c : candidates) {
        for (int q = 0; q < numberOfPartitions; q++) {
            if (q == c.partition || targets[q].size() >= TemporalRetriever::MAX_EXPAND_NODES) continue;
            if (seen[q].insert(c.node).second) targets[q].push_back(c.node);
        }
    }
    for (auto it = targets.begin(); it != targets.end();) it = it->second.empty() ? targets.erase(it) : std::next(it);
    return targets;
}

TemporalRagCoordinator::Retrieval TemporalRagCoordinator::retrieveAll(SQLiteDBInterface* sqlite, int graphId,
                                                                      int numberOfPartitions,
                                                                      const std::vector<std::string>& questions) {
    Retrieval out;
    if (questions.empty()) return out;
    const std::vector<Endpoint> owners = findOwners(sqlite, graphId, numberOfPartitions);

    // Round 1: every objective in every partition, in parallel.
    struct Job {
        int partition;
        json request;
        json reply;
    };
    std::vector<Job> jobs;
    for (const std::string& question : questions) {
        for (int p = 0; p < numberOfPartitions; p++) {
            jobs.push_back({p, json{{"graph_id", graphId}, {"partition_id", p}, {"question", question}}, json()});
        }
    }
    auto runJobs = [&owners](std::vector<Job>& batch) {
        std::vector<std::thread> threads;
        for (Job& job : batch) {
            if (owners[job.partition].host.empty()) {
                job.reply = {{"error", "no worker for this partition"}};
                continue;
            }
            threads.emplace_back([&job, owner = owners[job.partition]]() {
                job.reply = askWorker(owner.host, owner.port, job.request);
            });
        }
        for (auto& t : threads) t.join();
    };
    runJobs(jobs);

    std::vector<std::pair<int, json>> rawFacts;
    std::set<std::string> warned;
    auto collect = [&](const std::vector<Job>& batch) {
        for (const Job& job : batch) {
            for (const char* key : {"error", "warning"}) {
                if (job.reply.contains(key) && job.reply[key].is_string()) {
                    const std::string text = "partition " + std::to_string(job.partition) + ": " +
                                             job.reply[key].get<std::string>();
                    if (warned.insert(text).second) out.warnings.push_back(text);
                }
            }
            if (!job.reply.contains("facts") || !job.reply["facts"].is_array()) continue;
            for (const json& fact : job.reply["facts"]) rawFacts.emplace_back(job.partition, fact);
        }
    };
    collect(jobs);

    // Round 2: nodes reached here are expanded in the other partitions (cross-partition hop).
    std::vector<Job> expansions;
    for (const auto& [partition, nodes] : expansionTargets(rawFacts, numberOfPartitions)) {
        expansions.push_back({partition,
                              json{{"op", "expand"}, {"graph_id", graphId}, {"partition_id", partition},
                                   {"question", questions.front()}, {"nodes", nodes}},
                              json()});
    }
    runJobs(expansions);
    const size_t beforeExpansion = rawFacts.size();
    collect(expansions);
    out.expandedFacts = rawFacts.size() - beforeExpansion;

    for (const auto& item : rawFacts) {
        if (auto record = FactRecord::fromJson(item.second)) out.facts.push_back(*record);
    }
    temporal_coordinator_logger.info("Temporal retrieval for graph " + std::to_string(graphId) + ": " +
                                     std::to_string(questions.size()) + " objectives, " +
                                     std::to_string(out.facts.size()) + " facts (" +
                                     std::to_string(out.expandedFacts) + " from cross-partition expansion), " +
                                     std::to_string(out.warnings.size()) + " warnings");
    return out;
}

void TemporalRagCoordinator::tfactsCommand(int connFd, SQLiteDBInterface* sqlite, int numberOfPartitions,
                                           bool* loopExit) {
    int graphId = 0;
    std::string question;
    if (!readGraphAndQuestion(connFd, sqlite, loopExit, &graphId, &question)) return;

    const TemporalQuestion parsed = TemporalQuestion::parse(question, today());
    const Retrieval retrieval = retrieveAll(sqlite, graphId, numberOfPartitions, std::vector<std::string>{question});
    const auto ranked = TemporalRanker::rank(retrieval.facts, parsed);

    writeLine(connFd, "Question time: " + parsed.describe());
    for (const auto& warning : retrieval.warnings) writeLine(connFd, "Warning: " + warning);
    writeLine(connFd, "Facts retrieved: " + std::to_string(retrieval.facts.size()) + ", kept after ranking: " +
                          std::to_string(ranked.size()));
    for (size_t i = 0; i < ranked.size(); i++) {
        const FactRecord& f = ranked[i];
        writeLine(connFd, AnswerContext::formatFact(i + 1, f) + "  {score=" + score(f.score) +
                              " node=" + score(f.nodeSim) + " rel=" + (f.relSim ? score(*f.relSim) : "none") +
                              " time=" + score(f.timeWeight) + " hop=" + std::to_string(f.hop) +
                              " p=" + std::to_string(f.partition) + "}");
    }
    finish(connFd);
}

void TemporalRagCoordinator::tgraphragCommand(int connFd, SQLiteDBInterface* sqlite,
                                              PerformanceSQLiteDBInterface* perfSqlite, JobScheduler* jobScheduler,
                                              const std::string& masterIP, int numberOfPartitions, bool canCalibrate,
                                              bool* loopExit) {
    int graphId = 0;
    std::string question;
    if (!readGraphAndQuestion(connFd, sqlite, loopExit, &graphId, &question)) return;
    auto runner = ask(connFd, "LLM runner hostname:port:");
    auto engine = runner ? ask(connFd, "LLM inference engine? ollama/vllm?") : std::nullopt;
    auto model = engine ? ask(connFd, "What is the LLM you want to use?:") : std::nullopt;
    if (!model) {
        *loopExit = true;
        return;
    }
    if (*engine != "ollama" && *engine != "vllm") return finish(connFd, "inference engine must be ollama or vllm");
    if (runner->empty() || model->empty()) return finish(connFd, "LLM runner and model are required");

    // Run as a GQSM job, like graphrag: queued by priority, timed against the graph's SLA, calibrated.
    const std::string graphIdText = std::to_string(graphId);
    JobRequest job;
    job.setJobId(std::to_string(JasmineGraphFrontEndCommon::getUid()));
    job.setJobType(TEMPORAL_GRAPHRAG);
    job.setMasterIP(masterIP);
    job.setPriority(Conts::HIGH_PRIORITY_DEFAULT_VALUE);
    job.addParameter("query", question);
    job.addParameter("llm_runner", *runner);
    job.addParameter("llm_engine", *engine);
    job.addParameter("llm_model", *model);
    job.addParameter(Conts::PARAM_KEYS::GRAPH_ID, graphIdText);
    job.addParameter(Conts::PARAM_KEYS::CATEGORY, Conts::SLA_CATEGORY::LATENCY);
    job.addParameter(Conts::PARAM_KEYS::NO_OF_PARTITIONS, std::to_string(numberOfPartitions));
    job.addParameter(Conts::PARAM_KEYS::CONN_FILE_DESCRIPTOR, std::to_string(connFd));
    const long graphSLA = JasmineGraphFrontEndCommon::getSLAForGraphId(sqlite, perfSqlite, graphIdText,
                                                                       TEMPORAL_GRAPHRAG, Conts::SLA_CATEGORY::LATENCY);
    job.addParameter(Conts::PARAM_KEYS::GRAPH_SLA, std::to_string(graphSLA));
    if (graphSLA == 0 && JasmineGraphFrontEnd::areRunningJobsForSameGraph()) {
        job.addParameter(Conts::PARAM_KEYS::AUTO_CALIBRATION, canCalibrate ? "false" : "true");
    }
    job.addParameter(Conts::PARAM_KEYS::CAN_CALIBRATE, canCalibrate ? "true" : "false");

    jobScheduler->pushJob(job);
    JobResponse response = jobScheduler->getResult(job);
    finish(connFd, response.getParameter(Conts::PARAM_KEYS::ERROR_MESSAGE));
}

std::string TemporalRagCoordinator::answer(int connFd, SQLiteDBInterface* sqlite, int graphId, int numberOfPartitions,
                                           const std::string& question, const std::string& runner,
                                           const std::string& engine, const std::string& model) {
    const auto started = std::chrono::steady_clock::now();
    const TemporalLLMClient client(runner, engine, model);
    const TemporalQuestion parsed = TemporalQuestion::parse(question, today());

    std::string planNote;
    const TemporalPlanner::Plan plan = TemporalPlanner::plan(question, client, &planNote);
    const Retrieval retrieval = retrieveAll(sqlite, graphId, numberOfPartitions, plan.objectives);
    const auto facts = AnswerContext::displayOrder(TemporalRanker::rank(retrieval.facts, parsed), parsed);
    const std::string prompt = AnswerContext::buildPrompt(question, parsed, facts);

    writeLine(connFd, "Question time: " + parsed.describe());
    if (plan.decomposed) {
        std::string objectives;
        for (size_t i = 1; i < plan.objectives.size(); i++) objectives += (i > 1 ? " | " : "") + plan.objectives[i];
        writeLine(connFd, "Plan: decomposed into " + std::to_string(plan.objectives.size() - 1) +
                              " searches (plus the question): " + objectives);
    }
    if (!planNote.empty()) writeLine(connFd, "Note: " + planNote);
    if (retrieval.expandedFacts > 0) {
        writeLine(connFd, "Cross-partition expansion added " + std::to_string(retrieval.expandedFacts) + " facts");
    }
    for (const auto& warning : retrieval.warnings) writeLine(connFd, "Warning: " + warning);

    std::string error;
    // Nothing retrieved: the rules would make the model say NOT_FOUND anyway, so skip the call.
    const auto reply = facts.empty() ? std::optional<std::string>(AnswerContext::NOT_FOUND)
                                     : client.generate(prompt, &error);
    std::vector<size_t> shown;
    if (reply) {
        std::istringstream lines(*reply);
        std::string line;
        bool first = true;
        while (std::getline(lines, line)) {
            line = TemporalText::trim(line);
            if (line.empty()) continue;
            writeLine(connFd, (first ? "Answer: " : "        ") + line);
            first = false;
        }
        shown = AnswerContext::citedFacts(*reply, facts.size());
    } else {
        writeLine(connFd, "Answer: (the answer model did not respond: " + error + ")");
    }
    if (shown.empty()) {
        for (size_t i = 1; i <= facts.size(); i++) shown.push_back(i);
    }
    writeLine(connFd, facts.empty() ? "Facts used: none found" : "Facts used:");
    for (size_t n : shown) writeLine(connFd, AnswerContext::formatFact(n, facts[n - 1]));

    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    temporal_coordinator_logger.info("tgraphrag on graph " + std::to_string(graphId) + " took " +
                                     std::to_string(ms.count()) + " ms");
    return "";  // a model failure is already part of the reply
}
