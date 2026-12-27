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
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

/**
 * Similarity between the question and a relation type, for one request.
 *
 * Lookup order for each distinct type: this request's cache, then the edge FAISS index, then a one-off
 * embedding of the type text. If all fail the result is nullopt and the ranker falls back to the node
 * similarity alone. The index is checked with `exists` first because FaissIndex::getEmbeddingById returns a
 * zero vector (not an error) for a missing key. Nothing is ever written to the index.
 */
class RelationSimCache {
 public:
    using ExistsFn = std::function<bool(const std::string&)>;
    using VectorFn = std::function<std::vector<float>(const std::string&)>;

    RelationSimCache(std::vector<float> question, size_t dimension, ExistsFn existsInIndex, VectorFn fromIndex,
                     VectorFn embed);

    std::optional<double> similarity(const std::string& relationType);

    /** Cosine similarity; nullopt when sizes differ, a vector is empty, or a vector is all zeros. */
    static std::optional<double> cosine(const std::vector<float>& a, const std::vector<float>& b);

    size_t embedCalls() const { return embedCalls_; }

 private:
    std::optional<double> usable(const std::vector<float>& vector) const;

    std::vector<float> question_;
    size_t dimension_;
    ExistsFn existsInIndex_;
    VectorFn fromIndex_;
    VectorFn embed_;
    std::unordered_map<std::string, std::optional<double>> cache_;
    size_t embedCalls_ = 0;
};
