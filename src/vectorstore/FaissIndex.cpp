/**
Copyright 2025 JasmineGraph Team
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
#include "FaissIndex.h"

#include <faiss/IndexFlat.h>
#include <faiss/IndexIDMap.h>
#include <faiss/index_io.h>
#include <faiss/IndexIVFPQ.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "../frontend/core/executor/impl/StreamingTriangleCountExecutor.h"
#include "../util/logger/Logger.h"

// Static members
std::unique_ptr<FaissIndex> FaissIndex::instance = nullptr;
std::once_flag FaissIndex::initFlag;
Logger faiss_index_logger;
std::unordered_map<std::string, std::unique_ptr<FaissIndex>> FaissIndex::instances;

std::mutex FaissIndex::instancesMutex;
FaissIndex* FaissIndex::getInstance(int embeddingDim,
                                    const std::string& filepath) {
    std::lock_guard<std::mutex> lock(instancesMutex);

    auto it = instances.find(filepath);
    if (it != instances.end()) {
        it->second->reloadIfChanged();
        return it->second.get();
    }

    FaissIndex* index = new FaissIndex (embeddingDim, filepath);
    instances.emplace(filepath, index);
    return index;
}

void FaissIndex::dropInstances(const std::string& pathPrefix) {
    std::lock_guard<std::mutex> lock(instancesMutex);
    for (auto it = instances.begin(); it != instances.end();) {
        if (it->first.rfind(pathPrefix, 0) == 0) {
            (void)it->second.release();  // a running query may still use it, and its destructor writes the file again
            it = instances.erase(it);
        } else {
            ++it;
        }
    }
}

FaissIndex::FaissIndex(int embeddingDim, const std::string& filepath)
    : dim(embeddingDim), filePath(filepath) {
  load(filepath);
}

FaissIndex::~FaissIndex() {
  try {
    if (changedBy == getpid()) {
      faiss_index_logger.info("saving FAISS index from destructor");
      save(filePath);
    }
  } catch (const std::exception& e) {
    faiss_index_logger.error("[FaissIndex] Failed to auto-save index: " +
                             std::string(e.what()));
  }
  delete index;
}

faiss::idx_t FaissIndex::add(const std::vector<float>& embedding,
                             std::string nodeId) {
  if (embedding.size() != dim) {
    throw std::runtime_error("Embedding dimension mismatch!");
  }
    try {
        std::unique_lock<std::mutex> lock(mtx);

        // A second embedding would leave the first one in the index without a node
        auto existing = nodeIdToEmbeddingIdMap.find(nodeId);
        if (existing != nodeIdToEmbeddingIdMap.end()) {
            return existing->second;
        }

        faiss::idx_t new_id = index->ntotal;
        faiss_index_logger.debug("[FaissIndex] Adding new embedding with nodeId: " +
                                 nodeId + ", assigned id: " + std::to_string(new_id));

        index->add(1, embedding.data());
        changedBy = getpid();
        unsaved = true;

        faiss_index_logger.debug(
            "[FaissIndex] Embedding added to index. Updating nodeEmbeddingMap.");
        nodeIdToEmbeddingIdMap[nodeId] = new_id;
        embeddingIdToNodeIdMap[new_id] = nodeId;
        lock.unlock();
        return new_id;
    } catch (const std::exception& e) {
        throw std::runtime_error("Failed to reconstruct embedding for ID " + nodeId);
    }
}

std::vector<std::pair<faiss::idx_t, float>> FaissIndex::search(
    const std::vector<float>& query, int k) {
  if (query.size() != dim) {
    throw std::runtime_error("Query dimension mismatch!");
  }

  std::lock_guard<std::mutex> lock(mtx);
  // Older indexes can have embeddings without a node. Search for that many more, so that k others remain.
  const faiss::idx_t withNode = embeddingIdToNodeIdMap.size();
  const faiss::idx_t count = std::min(index->ntotal, k + std::max<faiss::idx_t>(0, index->ntotal - withNode));
  std::vector<std::pair<faiss::idx_t, float>> results;
  if (count <= 0) {
    return results;
  }
  std::vector<faiss::idx_t> indices(count);
  std::vector<float> distances(count);
  index->search(1, query.data(), count, distances.data(), indices.data());
  for (faiss::idx_t i = 0; i < count && results.size() < static_cast<size_t>(k); i++) {
    if (embeddingIdToNodeIdMap.find(indices[i]) != embeddingIdToNodeIdMap.end()) {
      results.emplace_back(indices[i], distances[i]);
    }
  }
  return results;
}

void FaissIndex::save(const std::string& filepath) {
  std::lock_guard<std::mutex> lock(mtx);
  // Other processes load the files at any time, so replace each of them in one step. The map comes last, because an
  // embedding without a node is skipped, but a node without an embedding is an error.
  const std::string suffix = ".tmp" + std::to_string(getpid());
  const std::string mapPath = filepath + ".map";

  faiss::write_index(index, (filepath + suffix).c_str());
  std::ofstream mapFile(mapPath + suffix, std::ios::binary);
  size_t size = nodeIdToEmbeddingIdMap.size();
  mapFile.write(reinterpret_cast<const char*>(&size), sizeof(size));
  for (const auto& entry : nodeIdToEmbeddingIdMap) {
    size_t keyLen = entry.first.size();
    mapFile.write(reinterpret_cast<const char*>(&keyLen), sizeof(keyLen));
    mapFile.write(entry.first.data(), keyLen);
    mapFile.write(reinterpret_cast<const char*>(&entry.second),
                  sizeof(entry.second));
  }
  mapFile.close();

  const FileVersion newVersion = getFileVersion(mapPath + suffix);
  if (mapFile.fail() || std::rename((filepath + suffix).c_str(), filepath.c_str()) != 0 ||
      std::rename((mapPath + suffix).c_str(), mapPath.c_str()) != 0) {
    throw std::runtime_error("Failed to write " + filepath);
  }
  version = newVersion;
  unsaved = false;
}

void FaissIndex::save() {
  try {
    save(filePath);
    faiss_index_logger.info("[FaissIndex] Saved index");
  } catch (const std::exception& e) {
    faiss_index_logger.error(std::string("Failed to save index: ") + e.what());
  }
}

FaissIndex::FileVersion FaissIndex::getFileVersion(const std::string& path) {
  struct stat info = {};
  if (stat(path.c_str(), &info) != 0) {
    return {};
  }
  return {info.st_ino, info.st_mtim.tv_sec, info.st_mtim.tv_nsec};
}

void FaissIndex::reloadIfChanged() {
  // Do not wait for another reload. In a process that was forked during one, the lock is never released.
  std::unique_lock<std::mutex> reloadLock(reloadMutex, std::try_to_lock);
  if (!reloadLock.owns_lock()) {
    return;
  }
  const FileVersion current = getFileVersion(filePath + ".map");
  {
    std::lock_guard<std::mutex> lock(mtx);
    if (unsaved || current == FileVersion() || current == version) {
      return;
    }
  }
  try {
    load(filePath);
  } catch (const std::exception& e) {
    faiss_index_logger.error("Failed to reload " + filePath + ": " + e.what());
  }
}

void FaissIndex::load(const std::string& filepath) {
  faiss_index_logger.info("Loading FAISS index from: " + filepath);
  // Read the map before the index, in the opposite order of save(), so that every node in it has an embedding
  const FileVersion newVersion = getFileVersion(filepath + ".map");
  std::unordered_map<std::string, faiss::idx_t> newNodeIds;
  std::unordered_map<faiss::idx_t, std::string> newEmbeddingIds;
  readMap(filepath + ".map", newNodeIds, newEmbeddingIds);

  std::unique_ptr<faiss::IndexFlatL2> newIndex;
  if (std::ifstream(filepath, std::ios::binary).good()) {
    std::unique_ptr<faiss::Index> loaded(faiss::read_index(filepath.c_str()));
    if (!dynamic_cast<faiss::IndexFlatL2*>(loaded.get())) {
      throw std::runtime_error("Loaded FAISS index is not L2 Flat index.");
    }
    newIndex.reset(static_cast<faiss::IndexFlatL2*>(loaded.release()));
  } else {
    newIndex = std::make_unique<faiss::IndexFlatL2>(dim);
  }

  std::lock_guard<std::mutex> lock(mtx);
  if (unsaved) {
    return;  // embeddings were added in the meantime
  }
  delete index;
  index = newIndex.release();
  nodeIdToEmbeddingIdMap.swap(newNodeIds);
  embeddingIdToNodeIdMap.swap(newEmbeddingIds);
  version = newVersion;
  faiss_index_logger.info(
      "[FaissIndex::load] FAISS index loaded successfully.");
}

void FaissIndex::readMap(const std::string& path, std::unordered_map<std::string, faiss::idx_t>& nodeIds,
                         std::unordered_map<faiss::idx_t, std::string>& embeddingIds) {
  std::ifstream mapFile(path, std::ios::binary);
  if (!mapFile.is_open()) {
    faiss_index_logger.warn(
        "[FaissIndex::load] [Warning] Mapping file not found, nodeEmbeddingMap "
        "will be empty.");

    return;
  }

  size_t size = 0;
  if (!mapFile.read(reinterpret_cast<char*>(&size), sizeof(size))) {
    faiss_index_logger.error("[FaissIndex::load] Failed to read mapping size.");
    return;
  }

  for (size_t i = 0; i < size; i++) {
    size_t keyLen = 0;

    if (!mapFile.read(reinterpret_cast<char*>(&keyLen), sizeof(keyLen))) {
      std::cerr << "[FaissIndex::load] Unexpected EOF while reading key length."
                << std::endl;
      break;
    }

    // Sanity check key length
    if (keyLen == 0 || keyLen > 1024) {
      faiss_index_logger.warn("[FaissIndex::load] Invalid key length " +
                              std::to_string(keyLen) + ", skipping entry.");
      // Skip the value if key length is invalid
      faiss::idx_t dummy;
      if (!mapFile.read(reinterpret_cast<char*>(&dummy), sizeof(dummy))) {
        std::cerr << "[FaissIndex::load] Unexpected EOF while skipping value."
                  << std::endl;
      }
      continue;
    }

    std::string key(keyLen, '\0');
    if (!mapFile.read(&key[0], keyLen)) {
      faiss_index_logger.debug(
          "[FaissIndex::load] Unexpected EOF while reading key.");
      break;
    }

    // Remove trailing null bytes if present
    size_t realLen = strnlen(key.c_str(), keyLen);
    key.resize(realLen);

    faiss::idx_t value = 0;
    if (!mapFile.read(reinterpret_cast<char*>(&value), sizeof(value))) {
      break;
    }
    nodeIds[key] = value;
    embeddingIds[value] = key;
  }

  mapFile.close();
}


bool FaissIndex::isEmbeddingExist(std::string nodeId) {
    std::lock_guard<std::mutex> lock(mtx);

    if (!index) {
        throw std::runtime_error("FAISS index not initialized.");
    }

    try {
        return  nodeIdToEmbeddingIdMap.find(nodeId) != nodeIdToEmbeddingIdMap.end();
    } catch (const std::exception& e) {
        throw std::runtime_error(
            std::string("Failed to reconstruct embedding for ID ") + nodeId + ": " +
            e.what());
    }
}
std::vector<float> FaissIndex::getEmbeddingById(std::string nodeId) {
  std::lock_guard<std::mutex> lock(mtx);

  if (!index) {
    throw std::runtime_error("FAISS index not initialized.");
  }

  // Allocate vector for reconstructed embedding
  std::vector<float> embedding(dim);

  try {
    // FAISS reconstruct expects the **internal index position**, not
    // necessarily the ID If using IndexIDMap, reconstruct the vector for a
    // given ID
    if (nodeIdToEmbeddingIdMap.find(nodeId) == nodeIdToEmbeddingIdMap.end()) {
      return embedding;  // Return empty vector if nodeId not found
    }
    faiss::idx_t id = nodeIdToEmbeddingIdMap.at(nodeId.c_str());
    if (id < 0 || id >= index->ntotal) {
      throw std::out_of_range("ID out of range in FAISS index.");
    }
    index->reconstruct(id, embedding.data());
  } catch (const std::exception& e) {
    throw std::runtime_error(
        std::string("Failed to reconstruct embedding for ID ") + nodeId + ": " +
        e.what());
  }

  return embedding;
}

std::string FaissIndex::getNodeIdFromEmbeddingId(faiss::idx_t embeddingId) {
  std::lock_guard<std::mutex> lock(mtx);
  auto it = embeddingIdToNodeIdMap.find(embeddingId);
  if (it == embeddingIdToNodeIdMap.end()) {
    throw std::runtime_error("Node ID not found for embedding ID: " +
                             std::to_string(embeddingId));
  }

  return it->second;  // access the nodeId from the right map
}

std::vector<std::vector<float>>
FaissIndex::getEmbeddingsByIds(const std::vector<std::string>& nodeIds) {
    std::lock_guard<std::mutex> lock(mtx);

    if (!index) {
        throw std::runtime_error("FAISS index not initialized.");
    }

    std::vector<std::vector<float>> results;
    results.reserve(nodeIds.size());

    for (const auto& nodeId : nodeIds) {
        auto it = nodeIdToEmbeddingIdMap.find(nodeId);
        if (it == nodeIdToEmbeddingIdMap.end()) {
            // push empty embedding or skip — your choice
            results.emplace_back(dim, 0.0f);
            continue;
        }

        faiss::idx_t id = it->second;
        if (id < 0 || id >= index->ntotal) {
            results.emplace_back(dim, 0.0f);
            continue;
        }

        std::vector<float> emb(dim);
        index->reconstruct(id, emb.data());
        results.emplace_back(std::move(emb));
    }

    return results;
}

