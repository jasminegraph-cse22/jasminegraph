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

#include "RelationSimCache.h"

#include <cmath>
#include <utility>

RelationSimCache::RelationSimCache(std::vector<float> question, size_t dimension, ExistsFn existsInIndex,
                                   VectorFn fromIndex, VectorFn embed)
    : question_(std::move(question)),
      dimension_(dimension),
      existsInIndex_(std::move(existsInIndex)),
      fromIndex_(std::move(fromIndex)),
      embed_(std::move(embed)) {}

std::optional<double> RelationSimCache::cosine(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.empty() || a.size() != b.size()) return std::nullopt;
    double dot = 0.0;
    double normA = 0.0;
    double normB = 0.0;
    for (size_t i = 0; i < a.size(); i++) {
        dot += static_cast<double>(a[i]) * b[i];
        normA += static_cast<double>(a[i]) * a[i];
        normB += static_cast<double>(b[i]) * b[i];
    }
    if (normA == 0.0 || normB == 0.0) return std::nullopt;
    return dot / (std::sqrt(normA) * std::sqrt(normB));
}

std::optional<double> RelationSimCache::usable(const std::vector<float>& vector) const {
    if (vector.size() != dimension_) return std::nullopt;
    return cosine(question_, vector);
}

std::optional<double> RelationSimCache::similarity(const std::string& relationType) {
    auto cached = cache_.find(relationType);
    if (cached != cache_.end()) return cached->second;

    std::optional<double> result;
    try {
        if (existsInIndex_ && fromIndex_ && existsInIndex_(relationType)) result = usable(fromIndex_(relationType));
    } catch (const std::exception&) {
        result.reset();
    }
    if (!result && embed_) {
        try {
            embedCalls_++;
            result = usable(embed_(relationType));
        } catch (const std::exception&) {
            result.reset();
        }
    }
    cache_.emplace(relationType, result);
    return result;
}
