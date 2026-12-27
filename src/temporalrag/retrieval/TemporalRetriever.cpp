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

#include "TemporalRetriever.h"

#include <sys/stat.h>

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "../../localstore/incremental/JasmineGraphIncrementalLocalStore.h"
#include "../../nativestore/MetaPropertyEdgeLink.h"
#include "../../nativestore/MetaPropertyLink.h"
#include "../../nativestore/NodeBlock.h"
#include "../../nativestore/PropertyEdgeLink.h"
#include "../../nativestore/PropertyLink.h"
#include "../../nativestore/RelationBlock.h"
#include "../../util/Utils.h"
#include "../../util/logger/Logger.h"
#include "../../vectorstore/FaissIndex.h"
#include "../../vectorstore/TextEmbedder.h"
#include "../common/WireFormat.h"
#include "../extraction/TemporalFact.h"
#include "RelationSimCache.h"

using json = nlohmann::json;

Logger temporal_retriever_logger;

namespace {

bool fileExists(const std::string& path) {
    struct stat st {};
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

int intProperty(const std::string& key, int fallback) {
    try {
        return std::stoi(Utils::getJasmineGraphProperty(key));
    } catch (const std::exception&) {
        return fallback;
    }
}

void closeStream(std::fstream*& stream) {
    if (stream) {
        stream->close();
        delete stream;
        stream = nullptr;
    }
}

/** Closes this thread's native store files without NodeManager::close(), which would rewrite the indexes. */
struct ThreadStoreCloser {
    ~ThreadStoreCloser() {
        closeStream(NodeBlock::nodesDB);
        closeStream(PropertyLink::propertiesDB);
        closeStream(MetaPropertyLink::metaPropertiesDB);
        closeStream(PropertyEdgeLink::edgePropertiesDB);
        closeStream(MetaPropertyEdgeLink::metaEdgePropertiesDB);
        closeStream(RelationBlock::relationsDB);
        closeStream(RelationBlock::centralRelationsDB);
    }
};

std::string valueOr(const std::map<std::string, std::string, std::less<>>& props, const std::string& key,
                    const std::string& fallback) {
    auto it = props.find(key);
    return (it != props.end() && !it->second.empty()) ? it->second : fallback;
}

/** State of one retrieval walk over one partition. */
class Walk {
 public:
    Walk(NodeManager* nm, FaissIndex* nodeIndex, RelationSimCache* relations, std::vector<float> question,
         int partition)
        : nm_(nm), nodeIndex_(nodeIndex), relations_(relations), question_(std::move(question)),
          partition_(partition) {}

    double nodeSimilarity(const std::string& nodeId) {
        auto it = nodeSims_.find(nodeId);
        if (it != nodeSims_.end()) return it->second;
        double sim = 0.0;
        try {
            sim = RelationSimCache::cosine(question_, nodeIndex_->getEmbeddingById(nodeId)).value_or(0.0);
        } catch (const std::exception&) {
            sim = 0.0;
        }
        nodeSims_.emplace(nodeId, sim);
        return sim;
    }

    /** Adds the facts of every relation of the node; neighbours reached by local relations go to `next`. */
    void expand(const std::string& nodeId, int hop, std::unordered_map<std::string, double>* next) {
        std::unique_ptr<NodeBlock> node(nm_->get(nodeId));
        if (!node) return;
        walkChain(*node, true, hop, next);
        walkChain(*node, false, hop, nullptr);
    }

    json takeFacts() { return std::move(facts_); }
    bool full() const { return facts_.size() >= TemporalRetriever::MAX_FACTS; }

 private:
    void walkChain(NodeBlock& node, bool local, int hop, std::unordered_map<std::string, double>* next) {
        RelationBlock* rel = local ? RelationBlock::getLocalRelation(node.edgeRef)
                                   : RelationBlock::getCentralRelation(node.centralEdgeRef);
        std::unordered_set<unsigned int> chain;
        size_t steps = 0;
        while (rel) {
            std::unique_ptr<RelationBlock> current(rel);
            rel = nullptr;
            if (steps++ >= TemporalRetriever::MAX_RELATIONS_PER_NODE || full()) break;
            if (!chain.insert(current->addr).second) break;  // a broken chain that loops back
            const bool isSource = current->source.address == node.addr;
            const std::string visitKey = (local ? "L" : "C") + std::to_string(current->addr);
            if (visited_.insert(visitKey).second) addFact(*current, node, hop, local ? next : nullptr, !local);
            if (local) {
                rel = isSource ? current->nextLocalSource() : current->nextLocalDestination();
            } else {
                rel = isSource ? current->nextCentralSource() : current->nextCentralDestination();
            }
        }
    }

    void addFact(RelationBlock& rel, const NodeBlock& from, int hop, std::unordered_map<std::string, double>* next,
                 bool cut) {
        const auto props = rel.getAllProperties();
        const std::string type = valueOr(props, "type", "");
        if (type.empty()) return;
        NodeBlock* src = rel.getSource();  // owned by rel
        NodeBlock* dst = rel.getDestination();
        if (!src || !dst) return;
        const auto srcProps = src->getAllProperties();
        const auto dstProps = dst->getAllProperties();
        const std::string srcId = std::to_string(src->nodeId);
        const std::string dstId = std::to_string(dst->nodeId);

        json fact = {{"subject", valueOr(srcProps, "name", valueOr(srcProps, "id", srcId))},
                     {"predicate", type},
                     {"object", valueOr(dstProps, "name", valueOr(dstProps, "id", dstId))},
                     {"edge_id", valueOr(props, "id", "")},
                     {"subject_id", srcId},
                     {"object_id", dstId},
                     {"partition", partition_},
                     {"hop", hop},
                     {"node_sim", std::max(nodeSimilarity(srcId), nodeSimilarity(dstId))},
                     {"rel_sim", nullptr}};
        for (const char* key : {"valid_from", "valid_to", "valid_from_prec", "valid_to_prec", "time_type",
                                "time_text"}) {
            const std::string value = valueOr(props, key, "");
            if (!value.empty()) fact[key] = value;
        }
        const auto relSim = relations_->similarity(type);
        if (relSim) fact["rel_sim"] = *relSim;
        const std::string other = (src->addr == from.addr) ? dstId : srcId;
        // A cut edge: the far node's own edges are in another partition. The master asks the other partitions
        // to expand it (cross-partition hop, like semantic beam search's remote expansion).
        if (cut) fact["far_node"] = other;
        facts_.push_back(std::move(fact));

        if (next) (*next)[other] = nodeSimilarity(other);
    }

    NodeManager* nm_;
    FaissIndex* nodeIndex_;
    RelationSimCache* relations_;
    std::vector<float> question_;
    int partition_;
    json facts_ = json::array();
    std::unordered_set<std::string> visited_;
    std::unordered_map<std::string, double> nodeSims_;
};

json errorResult(int partition, const std::string& error) {
    temporal_retriever_logger.error("Temporal retrieval, partition " + std::to_string(partition) + ": " + error);
    return json{{"partition", partition}, {"error", error}};
}

}  // namespace

std::vector<std::string> TemporalRetriever::requiredFiles(const std::string& dataFolder, int graphId,
                                                          int partitionId) {
    const std::string prefix = dataFolder + "/g" + std::to_string(graphId) + "_p" + std::to_string(partitionId);
    return {prefix + "_nodes.db",          prefix + "_nodes.index.db",      prefix + "_relations.db",
            prefix + "_central_relations.db", prefix + "_properties.db",    prefix + "_edge_properties.db",
            prefix + "_meta_properties.db",   prefix + "_meta_edge_properties.db"};
}

GraphConfig TemporalRetriever::readOnlyConfig(int graphId, int partitionId) {
    GraphConfig gc;
    gc.graphID = static_cast<unsigned int>(graphId);
    gc.partitionID = static_cast<unsigned int>(partitionId);
    gc.maxLabelSize = static_cast<unsigned long>(intProperty("org.jasminegraph.nativestore.max.label.size", 43));
    gc.openMode = NodeManager::FILE_MODE;  // "app": never truncate an existing partition
    return gc;
}

json TemporalRetriever::seedDump(int graphId, int partitionId) {
    try {
        const std::string dataFolder = Utils::getJasmineGraphProperty("org.jasminegraph.server.instance.datafolder");
        for (const std::string& path : requiredFiles(dataFolder, graphId, partitionId)) {
            if (!fileExists(path)) return errorResult(partitionId, "partition-not-found (missing " + path + ")");
        }
        ThreadStoreCloser closer;
        std::unique_ptr<NodeManager> nm(new NodeManager(readOnlyConfig(graphId, partitionId)));
        json nodes = json::array();
        json edges = json::array();
        long maxEdgeId = -1;
        for (const auto& entry : nm->nodeIndex) {
            std::unique_ptr<NodeBlock> node(nm->get(entry.first));
            if (!node) continue;
            const std::string name = valueOr(node->getAllProperties(), "name", "");
            nodes.push_back({entry.first, name});
            for (bool local : {true, false}) {
                RelationBlock* rel = local ? RelationBlock::getLocalRelation(node->edgeRef)
                                           : RelationBlock::getCentralRelation(node->centralEdgeRef);
                std::unordered_set<unsigned int> chain;
                while (rel) {
                    std::unique_ptr<RelationBlock> current(rel);
                    rel = nullptr;
                    if (chain.size() >= MAX_RELATIONS_PER_NODE || !chain.insert(current->addr).second) break;
                    const bool isSource = current->source.address == node->addr;
                    if (isSource) {  // each relation once, from its source
                        const auto props = current->getAllProperties();
                        const std::string edgeId = valueOr(props, "id", "");
                        const bool numericId = !edgeId.empty() && edgeId.size() < 10 &&
                                               edgeId.find_first_not_of("0123456789") == std::string::npos;
                        if (numericId) maxEdgeId = std::max(maxEdgeId, std::stol(edgeId));
                        NodeBlock* dst = current->getDestination();  // owned by current
                        if (local && dst) {
                            const std::string key = TemporalFact::edgeKey(
                                name, valueOr(props, "type", ""), valueOr(dst->getAllProperties(), "name", ""),
                                valueOr(props, "valid_from", ""), valueOr(props, "valid_to", ""));
                            edges.push_back({entry.first, std::to_string(dst->nodeId), key, numericId ? edgeId : ""});
                        }
                    }
                    if (local) {
                        rel = isSource ? current->nextLocalSource() : current->nextLocalDestination();
                    } else {
                        rel = isSource ? current->nextCentralSource() : current->nextCentralDestination();
                    }
                }
            }
        }
        return json{{"partition", partitionId}, {"nodes", nodes}, {"edges", edges}, {"max_edge_id", maxEdgeId}};
    } catch (const std::exception& e) {
        return errorResult(partitionId, std::string("seed failed: ") + e.what());
    }
}

std::vector<int> TemporalRetriever::heldPartitions(const StoreMap& stores, int graphId) {
    std::vector<int> partitions;
    const std::string prefix = std::to_string(graphId) + "_";
    for (const auto& entry : stores) {
        const std::string& key = entry.first;
        if (key.rfind(prefix, 0) != 0 || !entry.second) continue;
        const std::string rest = key.substr(prefix.size());
        if (!rest.empty() && rest.size() < 6 && rest.find_first_not_of("0123456789") == std::string::npos) {
            partitions.push_back(std::stoi(rest));
        }
    }
    return partitions;
}

json TemporalRetriever::retrieve(int graphId, int partitionId, const std::string& question, bool heldHere,
                                 const std::vector<std::string>* expandNodes) {
    try {
        const std::string dataFolder = Utils::getJasmineGraphProperty("org.jasminegraph.server.instance.datafolder");
        for (const std::string& path : requiredFiles(dataFolder, graphId, partitionId)) {
            if (!fileExists(path)) return errorResult(partitionId, "partition-not-found (missing " + path + ")");
        }
        const std::string prefix = dataFolder + "/g" + std::to_string(graphId) + "_p" + std::to_string(partitionId);
        json result = {{"partition", partitionId}, {"facts", json::array()}};
        // A worker that does not hold the partition must not create an empty in-memory index for it: FaissIndex's
        // destructor would later save that empty index over the real file.
        const bool nodeFile = fileExists(prefix + "_faiss.index");
        const bool edgeFile = fileExists(prefix + "_faiss_edge.index");
        if (!heldHere && !nodeFile) {
            result["warning"] = "no node vectors for this partition on this worker";
            return result;
        }

        const int dim = intProperty("org.jasminegraph.vectorstore.dimension", 768);
        TextEmbedder embedder(Utils::getJasmineGraphProperty("org.jasminegraph.vectorstore.embedding.ollama.endpoint"),
                              Utils::getJasmineGraphProperty("org.jasminegraph.vectorstore.embedding.model"));
        std::vector<float> questionVector;
        try {
            questionVector = embedder.embed(question);
        } catch (const std::exception& e) {
            return errorResult(partitionId, std::string("question embedding failed: ") + e.what());
        }
        if (questionVector.size() != static_cast<size_t>(dim)) {
            return errorResult(partitionId, "question embedding has the wrong size");
        }

        // Same keys as JasmineGraphIncrementalLocalStore, so a graph built in this worker process is read from
        // memory (its vectors may not be on disk yet); otherwise the index is loaded from the file. An empty
        // index (no file, nothing in memory) yields no seeds below.
        FaissIndex* nodeIndex = FaissIndex::getInstance(dim, prefix + "_faiss.index");
        FaissIndex* edgeIndex =
            (heldHere || edgeFile) ? FaissIndex::getInstance(dim, prefix + "_faiss_edge.index") : nullptr;
        RelationSimCache relations(
            questionVector, static_cast<size_t>(dim),
            [edgeIndex](const std::string& type) { return edgeIndex && edgeIndex->isEmbeddingExist(type); },
            [edgeIndex](const std::string& type) { return edgeIndex->getEmbeddingById(type); },
            [&embedder](const std::string& type) { return embedder.embed(type); });

        ThreadStoreCloser closer;  // declared before the NodeManager: closes files after it is destroyed
        std::unique_ptr<NodeManager> nm(new NodeManager(readOnlyConfig(graphId, partitionId)));
        Walk walk(nm.get(), nodeIndex, &relations, questionVector, partitionId);

        if (expandNodes) {
            // Cross-partition expansion: walk the given nodes (reached in other partitions) as hop 2.
            size_t walked = 0;
            for (const std::string& nodeId : *expandNodes) {
                if (walk.full() || walked++ >= MAX_EXPAND_NODES) break;
                walk.expand(nodeId, 2, nullptr);
            }
            result["facts"] = walk.takeFacts();
            result["expanded"] = std::min(walked, expandNodes->size());
            return result;
        }

        std::vector<std::pair<std::string, double>> seeds;
        for (const auto& [embeddingId, distance] : nodeIndex->search(questionVector, SEED_K)) {
            (void)distance;
            if (embeddingId < 0) continue;  // FAISS pads with -1 when the index has fewer than k vectors
            try {
                const std::string nodeId = nodeIndex->getNodeIdFromEmbeddingId(embeddingId);
                seeds.emplace_back(nodeId, walk.nodeSimilarity(nodeId));
            } catch (const std::exception&) {
                continue;
            }
        }
        std::sort(seeds.begin(), seeds.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        size_t keep = 0;
        while (keep < seeds.size() && seeds[keep].second >= SEED_MIN_SIM) keep++;
        seeds.resize(std::max(keep, std::min(MIN_SEEDS, seeds.size())));
        if (seeds.empty()) result["warning"] = "no node vectors in this partition";

        std::unordered_map<std::string, double> neighbours;
        for (const auto& seed : seeds) walk.expand(seed.first, 1, &neighbours);
        for (const auto& seed : seeds) neighbours.erase(seed.first);
        std::vector<std::pair<std::string, double>> hop2(neighbours.begin(), neighbours.end());
        std::sort(hop2.begin(), hop2.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (hop2.size() > HOP2_NODES) hop2.resize(HOP2_NODES);
        for (const auto& node : hop2) {
            if (walk.full()) break;
            walk.expand(node.first, 2, nullptr);
        }

        result["facts"] = walk.takeFacts();
        result["seeds"] = seeds.size();
        temporal_retriever_logger.info("Temporal retrieval g" + std::to_string(graphId) + "_p" +
                                       std::to_string(partitionId) + ": " + std::to_string(seeds.size()) +
                                       " seeds, " + std::to_string(result["facts"].size()) + " facts, " +
                                       std::to_string(relations.embedCalls()) + " relation types embedded");
        return result;
    } catch (const std::exception& e) {
        return errorResult(partitionId, std::string("unexpected error: ") + e.what());
    } catch (...) {
        return errorResult(partitionId, "unexpected error");
    }
}

void TemporalRetriever::serve(int connFd, const StoreMap& stores) {
    TemporalWire::setTimeouts(connFd, SOCKET_TIMEOUT_SECONDS);
    const std::string ok = "ok";
    if (!TemporalWire::sendAll(connFd, ok.data(), ok.size())) return;
    auto request = TemporalWire::recvFrame(connFd, 1024 * 1024);
    if (!request) {
        temporal_retriever_logger.error("Temporal retrieval: no request received");
        return;
    }
    json result;
    try {
        const json req = json::parse(*request);
        const int graphId = req.at("graph_id").get<int>();
        const std::vector<int> held = heldPartitions(stores, graphId);
        const std::string op = req.value("op", "");
        if (op == "holds") {
            result = {{"partitions", held}};
        } else if (op == "persist") {
            json saved = json::array();
            json timedOut = json::array();
            for (int p : held) {
                auto it = stores.find(std::to_string(graphId) + "_" + std::to_string(p));
                const bool drained = it->second->persistEmbeddings(PERSIST_TIMEOUT_SECONDS);
                (drained ? saved : timedOut).push_back(p);
            }
            result = {{"saved", saved}, {"timed_out", timedOut}};
        } else if (op == "seed") {
            const int partitionId = req.at("partition_id").get<int>();
            const bool heldHere = std::find(held.begin(), held.end(), partitionId) != held.end();
            result = heldHere ? seedDump(graphId, partitionId)
                              : errorResult(partitionId, "partition is not loaded on this worker");
        } else if (op == "expand") {
            const int partitionId = req.at("partition_id").get<int>();
            const bool heldHere = std::find(held.begin(), held.end(), partitionId) != held.end();
            const std::vector<std::string> nodes = req.at("nodes").get<std::vector<std::string>>();
            result = retrieve(graphId, partitionId, req.at("question").get<std::string>(), heldHere, &nodes);
        } else {
            const int partitionId = req.at("partition_id").get<int>();
            const bool heldHere = std::find(held.begin(), held.end(), partitionId) != held.end();
            result = retrieve(graphId, partitionId, req.at("question").get<std::string>(), heldHere);
        }
    } catch (const std::exception& e) {
        result = errorResult(-1, std::string("bad request: ") + e.what());
    }
    TemporalWire::sendFrame(connFd, result.dump(-1, ' ', false, json::error_handler_t::replace));
}
