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
#pragma once
#include <faiss/IndexFlat.h>
#include <faiss/IndexIDMap.h>
#include <sys/types.h>
#include <array>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
class FaissIndex {
 public:
  ~FaissIndex();
  static FaissIndex* getInstance(int embeddingDim, const std::string& filepath);
  /** Forgets the cached indexes whose file path starts with pathPrefix, without saving them. */
  static void dropInstances(const std::string& pathPrefix);
        faiss::idx_t add(const std::vector<float>& embedding, std::string nodeId);

  faiss::idx_t add(const std::vector<float>& embedding);

  // Search returns (id, distance) of up to k embeddings that belong to a node, the closest first
  std::vector<std::pair<faiss::idx_t, float>> search(
      const std::vector<float>& query, int k);

  void save(const std::string& filepath);
  void save();
  void load(const std::string& filepath);
  /** Loads the files again if another process has replaced them. Call it before a search, as a graph can grow. */
  void reloadIfChanged();
  bool isEmbeddingExist(std::string nodeId);
  bool isNodeEmbeddingExist(std::string nodeId);
  std::vector<float> getEmbeddingById(std::string id);
  std::string getNodeIdFromEmbeddingId(faiss::idx_t embeddingId);
  std::vector<std::vector<float>> getEmbeddingsByIds(const std::vector<std::string>& nodeIds);
  std::string getNodeIdFromEmbeddingId(std::string embeddingId) const;

 private:
  using FileVersion = std::array<int64_t, 3>;  // inode and modification time

  FaissIndex(int embeddingDim, const std::string& filepath);
  static FileVersion getFileVersion(const std::string& path);
  static void readMap(const std::string& path, std::unordered_map<std::string, faiss::idx_t>& nodeIds,
                      std::unordered_map<faiss::idx_t, std::string>& embeddingIds);

  int dim;
  faiss::IndexFlatL2* index = nullptr;
  std::mutex mtx;
  std::mutex reloadMutex;
  FileVersion version = {};  // version of the map file that this index was loaded from or saved to
  bool unsaved = false;      // whether embeddings were added since then
  std::string filePath;
  // The process that added embeddings. Forked processes have a copy of the index, and must not write it when they exit,
  // as many of them writing the same file at once damage it.
  pid_t changedBy = 0;
  std::unordered_map<std::string, faiss::idx_t>
      nodeIdToEmbeddingIdMap;  // Maps node IDs to FAISS IDs
  std::unordered_map<faiss::idx_t, std::string> embeddingIdToNodeIdMap;

  static std::unique_ptr<FaissIndex> instance;
  static std::once_flag initFlag;
       static std::unordered_map<std::string,
        std::unique_ptr<FaissIndex>> instances;
    static std::mutex instancesMutex;
};
